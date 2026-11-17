/* ChunkLoading - Forge's ForgeChunkManager (its own code: tickets, the per-mod limits of config/forgeChunkLoading.cfg,
 * forcedchunks.dat and the mods' LoadingCallbacks) over the engine's worlds.
 *
 * Forge keeps a forced chunk loaded and ticking through its patches to the chunk provider and WorldServer; here the
 * engine does (src/world.c world_force_chunk): a chunk some ticket holds is not unloaded however far the players are,
 * is loaded when it is forced, and gets its random ticks as a chunk near a player does. What Forge's
 * ForgeInternalHandler does on a world's load, save and unload - ForgeChunkManager.loadWorld (the tickets saved with
 * it, handed back to their mods), saveWorld and unloadWorld - Events does at the same points; ForceChunkEvent and
 * UnforceChunkEvent tell the engine. */
package slopcraft.forge;

import java.lang.reflect.Method;
import java.util.HashMap;
import java.util.Map;

import net.minecraft.util.math.ChunkPos;
import net.minecraft.world.World;
import net.minecraftforge.common.ForgeChunkManager;
import net.minecraftforge.common.MinecraftForge;
import net.minecraftforge.fml.common.eventhandler.SubscribeEvent;

public final class ChunkLoading {
    private ChunkLoading() {}

    private static boolean started;
    /** how many tickets force each chunk, per world */
    private static final Map<World, Map<ChunkPos, Integer>> HELD = new HashMap<>();

    /** ForgeModContainer's part: the configuration (captureConfig, loadConfiguration), and the events */
    public static synchronized void start() {
        if (started) return;
        started = true;
        config();
        MinecraftForge.EVENT_BUS.register(new ChunkLoading.Listener());
    }

    private static boolean configured;

    /** ForgeModContainer.preInit's part: the configuration, before the mods' own preInit (a mod adds its category to
     *  forgeChunkLoading.cfg there: SecurityCraft) */
    public static synchronized void config() {
        if (configured) return;
        configured = true;
        try {
            call("captureConfig", new Class<?>[] {java.io.File.class}, Host.configDir());
            call("loadConfiguration", new Class<?>[0]);
        } catch (Throwable t) {
            Host.log(1, "forge: ForgeChunkManager's configuration: " + t);
        }
    }

    private static Object call(String name, Class<?>[] types, Object... args) throws ReflectiveOperationException {
        Method m = ForgeChunkManager.class.getDeclaredMethod(name, types);
        m.setAccessible(true);
        return m.invoke(null, args);
    }

    private static void lifecycle(String name, World w) {
        if (!started || w == null) return;
        try { call(name, new Class<?>[] {World.class}, w); }
        catch (Throwable t) {
            Throwable c = t instanceof java.lang.reflect.InvocationTargetException ? t.getCause() : t;
            Host.log(1, "forge: ForgeChunkManager." + name + ": " + c);
            Host.logThrowable(c);
        }
    }

    /** WorldEvent.Load, before the mods' handlers (ForgeInternalHandler.onDimensionLoad) */
    static void worldLoad(World w) { lifecycle("loadWorld", w); }
    /** WorldEvent.Save (ForgeInternalHandler.onDimensionSave): Forge queues forcedchunks.dat on vanilla's file IO
     *  thread */
    static void worldSave(World w) {
        lifecycle("saveWorld", w);
        // saveWorld writes the whole file from the layer's tickets alone; the Lua mods' (src/mod_lua_sys.c, which keeps
        // the layer's in its own writes) go back in right after that write, on the same thread
        if (started && w != null && !w.isRemote)
            net.minecraft.world.storage.ThreadedFileIOBase.getThreadedIOInstance().queueIO(() -> {
                try { Engine.forcedMerge(w); } catch (Throwable t) { Host.log(1, "forge: forcedchunks.dat: " + t); }
                return false;
            });
    }

    private static final Map<String, String> SRG_IO = new HashMap<>();
    static {
        SRG_IO.put("threadedIOQueue", "field_75739_b");
        SRG_IO.put("writeQueuedCounter", "field_75740_c");
        SRG_IO.put("savedIOCounter", "field_75737_d");
    }

    /** a world going away: what was queued on vanilla's file IO thread (forcedchunks.dat) is waited for, a few
     *  seconds at most (a write that killed that thread, or a starved thread, must not hang the engine's shutdown) */
    private static void flushFileIO() {
        // vanilla runs that thread at the lowest priority, where a busy game (the engine renders flat out) can starve
        // it for seconds; while it is waited for it runs at the normal one
        Thread io = null;
        for (Thread x : Thread.getAllStackTraces().keySet()) if ("File IO Thread".equals(x.getName())) io = x;
        int prio = io != null ? io.getPriority() : Thread.NORM_PRIORITY;
        if (io != null) io.setPriority(Thread.NORM_PRIORITY);
        try { waitFileIO(); } finally { if (io != null) io.setPriority(prio); }
    }

    private static void waitFileIO() {
        Thread t = new Thread(() -> {
            try { net.minecraft.world.storage.ThreadedFileIOBase.getThreadedIOInstance().waitForFinish(); }
            catch (InterruptedException e) { /* given up on */ }
        }, "forcedchunks.dat flush");
        t.setDaemon(true);
        t.start();
        try { t.join(5000L); } catch (InterruptedException e) { Thread.currentThread().interrupt(); }
        if (!t.isAlive()) return;
        // (not interrupted: vanilla's waitForFinish would leave its waiting flag set; the daemon just goes on waiting)
        String state = "";
        try {
            net.minecraft.world.storage.ThreadedFileIOBase io = net.minecraft.world.storage.ThreadedFileIOBase.getThreadedIOInstance();
            for (String f : new String[] {"threadedIOQueue", "writeQueuedCounter", "savedIOCounter"}) {
                java.lang.reflect.Field fl = null;
                for (java.lang.reflect.Field c : io.getClass().getDeclaredFields())
                    if (c.getName().equals(f) || c.getName().equals(SRG_IO.get(f))) fl = c;
                if (fl == null) continue;
                fl.setAccessible(true);
                state += " " + f + "=" + fl.get(io);
            }
        } catch (Throwable x) { state = " (" + x + ")"; }
        Host.log(1, "forge: vanilla's file IO thread did not finish its writes:" + state);
        for (java.util.Map.Entry<Thread, StackTraceElement[]> e : Thread.getAllStackTraces().entrySet()) {
            if (!"File IO Thread".equals(e.getKey().getName())) continue;
            for (StackTraceElement el : e.getValue()) Host.log(1, "forge:   at " + el);
        }
    }

    /** WorldEvent.Unload (ForgeInternalHandler.onDimensionUnload): its tickets go, and the engine forgets its chunks */
    static void worldUnload(World w) {
        lifecycle("unloadWorld", w);
        if (started && w != null && !w.isRemote) flushFileIO();
        synchronized (HELD) {
            Map<ChunkPos, Integer> m = HELD.remove(w);
            if (m != null) for (ChunkPos p : m.keySet()) Engine.forceChunk(w, p.x, p.z, false);
        }
    }

    static void held(World w, ChunkPos p, int delta) {
        if (w == null || w.isRemote || p == null) return;
        synchronized (HELD) {
            Map<ChunkPos, Integer> m = HELD.computeIfAbsent(w, k -> new HashMap<>());
            int before = m.getOrDefault(p, 0), after = Math.max(0, before + delta);
            if (after == 0) m.remove(p); else m.put(p, after);
            if ((before == 0) != (after == 0)) Engine.forceChunk(w, p.x, p.z, after > 0);
        }
    }

    /* [forgegui] Forge has one bus, on which every ticket's ForceChunkEvent and UnforceChunkEvent is posted: a Lua mod's
     * ticket's here too (luaTicket, from src/mod_lua.c's ticket event: a Ticket of the Lua mod's id over the chunk -
     * the engine holds the chunk for the Lua ticket already, so it is not held again), and a Forge mod's ticket's
     * events reach the Lua mods' handlers after this bus's (Listener's LOWEST: Engine.ticketEvent) */
    private static ForgeChunkManager.Ticket luaPosting;
    private static java.lang.reflect.Constructor<ForgeChunkManager.Ticket> ticketMaker;
    private static java.lang.reflect.Field ticketChunks;
    private static boolean luaTicketFailed;

    static void luaTicket(boolean force, int dim, int cx, int cz, String mod, int type) {
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(true);
        try {
            World w = Peers.world(dim, false);
            if (w == null) return;
            if (ticketMaker == null) {
                ticketMaker = ForgeChunkManager.Ticket.class.getDeclaredConstructor(String.class, ForgeChunkManager.Type.class, World.class);
                ticketMaker.setAccessible(true);
                ticketChunks = ForgeChunkManager.Ticket.class.getDeclaredField("requestedChunks");
                ticketChunks.setAccessible(true);
            }
            ForgeChunkManager.Ticket t = ticketMaker.newInstance(mod, type == 1 ? ForgeChunkManager.Type.ENTITY : ForgeChunkManager.Type.NORMAL, w);
            ChunkPos p = new ChunkPos(cx, cz);
            @SuppressWarnings("unchecked")
            java.util.Set<ChunkPos> chunks = (java.util.Set<ChunkPos>) ticketChunks.get(t);
            if (force) chunks.add(p);   // forceChunk: requestedChunks.add(location), then the event
            ForgeChunkManager.Ticket was = luaPosting;
            luaPosting = t;
            try {
                MinecraftForge.EVENT_BUS.post(force ? new ForgeChunkManager.ForceChunkEvent(t, p) : new ForgeChunkManager.UnforceChunkEvent(t, p));
            } finally {
                luaPosting = was;
            }
        } catch (Throwable x) {
            if (!luaTicketFailed) { luaTicketFailed = true; Host.log(1, "forge: a Lua mod's ticket event: " + x); }
        } finally {
            Host.setLogicalServer(saved);
        }
    }

    static void toLua(boolean force, ForgeChunkManager.Ticket t, ChunkPos p) {
        if (t == null || t == luaPosting || p == null || t.world == null || t.world.isRemote) return;
        Engine.ticketEvent(force, t.world.sc_dim, p.x, p.z, t.getModId(), t.getType() == ForgeChunkManager.Type.ENTITY ? 1 : 0);
    }

    public static final class Listener {
        @SubscribeEvent
        public void onForce(ForgeChunkManager.ForceChunkEvent e) {
            if (e.getTicket() != luaPosting) held(e.getTicket().world, e.getLocation(), 1);
        }

        @SubscribeEvent
        public void onUnforce(ForgeChunkManager.UnforceChunkEvent e) {
            if (e.getTicket() != luaPosting) held(e.getTicket().world, e.getLocation(), -1);
        }

        @SubscribeEvent(priority = net.minecraftforge.fml.common.eventhandler.EventPriority.LOWEST)
        public void forceToLua(ForgeChunkManager.ForceChunkEvent e) { toLua(true, e.getTicket(), e.getLocation()); }

        @SubscribeEvent(priority = net.minecraftforge.fml.common.eventhandler.EventPriority.LOWEST)
        public void unforceToLua(ForgeChunkManager.UnforceChunkEvent e) { toLua(false, e.getTicket(), e.getLocation()); }
    }
}

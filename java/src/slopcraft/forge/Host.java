/* Host - the Java entry points the C side calls (src/forge/forge_main.c), plus logging and mod error handling.
 * Every entry point catches Throwable: a Java failure is logged and reported as a neutral result, never an exception
 * in the C caller. A failure inside a mod's code is that one call's (Host.modError); only a mod that cannot be
 * constructed is disabled (Host.disableMod). */
package slopcraft.forge;

import java.io.*;
import java.util.*;
import net.minecraftforge.fml.common.ModContainer;

public final class Host {
    private Host() {}
    static File gameDir, configDir, root;
    /* FMLCommonHandler.getEffectiveSide, per thread as Forge's is (it asks which thread it is on): true while
     * server-side logic runs. The engine's callbacks set it around the Java they call; a thread that has not is the
     * client when it is the game's own thread (the one that booted the layer) and the server otherwise - the
     * integrated server's thread. One flag for both would let the server thread's side leak into the client's in
     * the middle of a call (IndustrialCraft's client tile entities then think they are the server's). */
    private static volatile Thread clientThread;
    private static final ThreadLocal<boolean[]> SIDE =
        ThreadLocal.withInitial(() -> new boolean[] { clientThread != null && Thread.currentThread() != clientThread });
    public static boolean logicalServer() { return SIDE.get()[0]; }
    public static void setLogicalServer(boolean server) { SIDE.get()[0] = server; }
    private static final Set<String> reported = new HashSet<>();

    public static File gameDir() { return gameDir; }
    public static File configDir() { if (!configDir.isDirectory()) configDir.mkdirs(); return configDir; }

    public static void log(int level, String msg) {
        try { Native.log(level, msg); } catch (Throwable t) { (level > 0 ? System.err : System.out).println(msg); }
    }

    public static void logThrowable(Throwable t) {
        if (t == null) return;
        StringWriter w = new StringWriter();
        t.printStackTrace(new PrintWriter(w));
        for (String line : w.toString().split("\r?\n")) log(1, "  " + line);
    }

    public static String safeToString(Object o) {
        try { return String.valueOf(o); } catch (Throwable t) { return "<toString failed: " + t + ">"; }
    }

    /* A mod failed: log it once with the stack trace and disable it (its listeners are removed, its blocks and items
     * fall back to plain behaviour, its lifecycle handlers stop being called). */
    public static void disableMod(ModContainer mc, String what, Throwable t) {
        if (!(mc instanceof SCModContainer)) { log(1, "forge: " + what); logThrowable(t); return; }
        SCModContainer m = (SCModContainer) mc;
        if (!m.disabled) {
            m.disabled = true;
            m.error = what + (t == null ? "" : ": " + t);
            log(1, "forge: mod " + m.modid + " " + what + "; the mod is disabled");
            logThrowable(t);
            net.minecraftforge.common.MinecraftForge.EVENT_BUS.unregisterMod(m);
            net.minecraftforge.common.MinecraftForge.TERRAIN_GEN_BUS.unregisterMod(m);
            net.minecraftforge.common.MinecraftForge.ORE_GEN_BUS.unregisterMod(m);
        }
    }

    /* failure in a callback of an object owned by a mod (block, item, tile entity, entity, gui...): attributed by the
     * registry namespace. The call is treated as not overridden (the caller's neutral result) and the mod stays
     * loaded: logged once per call site and kind of failure, counted against the mod (modError). */
    public static void fail(String ownerModId, String what, Throwable t) {
        modError(ownerModId == null ? null : ModLoader.byId(ownerModId), what, t);
    }

    /* A mod's code threw (an event handler, a lifecycle handler after construction, a block's or item's callback).
     * Real Forge would crash; here the failure is that one call's. The first failure of each kind (what + exception
     * class + where it was thrown) is logged with its stack trace; every failure counts against the mod, whose state on
     * the Mods screen then says how many there were and what the first one was. Disabling the whole mod is kept for
     * what leaves nothing to run: a mod that could not be constructed, or whose dependencies are missing. */
    public static void modError(ModContainer mc, String what, Throwable t) {
        SCModContainer m = mc instanceof SCModContainer ? (SCModContainer) mc : null;
        StackTraceElement[] st = t == null ? null : t.getStackTrace();
        String key = (m == null ? "?" : m.modid) + ":" + what + ":" + (t == null ? "" : t.getClass().getName())
                     + (st != null && st.length > 0 ? "@" + st[0] : "");
        boolean first;
        synchronized (reported) { first = reported.add(key); }
        if (m != null) {
            synchronized (m) {
                m.errors++;
                if (m.firstError == null) m.firstError = what + (t == null ? "" : ": " + t);
            }
        }
        if (first) {
            log(1, "forge: " + (m != null ? "mod " + m.modid + ": " : "") + what + (m != null ? " (the mod stays loaded)" : ""));
            logThrowable(t);
        }
    }

    /* ------------------------------------------------------------------ lifecycle (called from C) */
    /** Discovers and constructs the mods in <gameDir>/mods and runs pre-initialisation plus the registry events.
     *  Returns the number of mods loaded (0: nothing to do). */
    public static int boot(String gameDirPath, String rootPath) {
        clientThread = Thread.currentThread();
        try {
            gameDir = new File(gameDirPath);
            root = new File(rootPath);
            configDir = new File(gameDir, "config");
            // the mods' access transformers (FMLAT), before vanilla's classes are defined: the full shim has them
            try { Class.forName("slopcraft.forge.ModAccessTransformer").getMethod("install", File.class).invoke(null, new File(gameDir, "mods")); }
            catch (ClassNotFoundException e) { /* the loader-only shim */ }
            catch (Throwable t) { log(1, "forge: mod access transformers: " + t); }
            Registrar.importVanilla();
            int n = ModLoader.discover(new File(gameDir, "mods"));
            if (n == 0) return 0;
            // the engine's GL context, the mods' too from here on (the full shim: slopcraft.forge.client.GLBridge),
            // as Forge's mods find the display made before they are constructed
            glBridge("init");
            ModLoader.construct();
            ModLoader.preInit();
            ModLoader.registries();
            return ModLoader.MODS.size();
        } catch (Throwable t) {
            log(1, "forge: mod loading failed");
            logThrowable(t);
            return -1;
        } finally {
            glBridge("settle");
        }
    }

    /** a static method of the full shim's GLBridge, which the loader-only shim does not have */
    private static void glBridge(String method) {
        try { Class.forName("slopcraft.forge.client.GLBridge").getMethod(method).invoke(null); }
        catch (ClassNotFoundException e) { /* the loader-only shim */ }
        catch (Throwable t) { log(1, "forge: GLBridge." + method + ": " + t); }
    }

    /** After the resource reload (models, textures, sounds): init, IMC, postInit, load complete. */
    public static void finishLoading() {
        // the full shim's resource reload listeners (IReloadableResourceManager), before init as in vanilla
        try { Class.forName("slopcraft.forge.client.SCResourceManager").getMethod("reloadIfNeeded").invoke(null); }
        catch (ClassNotFoundException e) { /* the loader-only shim has none */ }
        catch (Throwable t) { log(1, "forge: resource reload listeners: " + t); }
        try { ModLoader.finish(); } catch (Throwable t) { log(1, "forge: mod initialisation failed"); logThrowable(t); }
        glBridge("settle");
    }

    /** One line per mod for the Mods screen: modid \t name \t version \t authors \t description \t url \t state */
    public static String[] modList() {
        List<String> out = new ArrayList<>();
        // a coremod's own container (MixinBooter's) is in FML's mod list too
        for (ModContainer c : ModLoader.foreignContainers()) {
            try {
                File src = c.getSource();
                out.add(c.getModId() + "\t" + c.getName() + "\t" + c.getVersion() + "\t\t" + String.valueOf(c.getMetadata() == null ? "" : c.getMetadata().description).replace('\t', ' ').replace('\n', ' ')
                        + "\t\tloaded\t" + (src == null ? "" : src.getName()));
            } catch (Throwable t) { /* a container that cannot describe itself is left off the list */ }
        }
        for (SCModContainer m : ModLoader.MODS) {
            String state = m.disabled ? "errored: " + m.error : "loaded";
            String desc = m.metadata.description;
            if (!m.disabled && m.errors > 0) desc = m.errors + " error(s) in its code (see the log), the first: " + m.firstError + ". " + desc;
            out.add(m.modid + "\t" + m.getName() + "\t" + m.getVersion() + "\t" + m.metadata.getAuthorList() + "\t" + desc.replace('\t', ' ').replace('\n', ' ') + "\t" + m.metadata.url + "\t" + state + "\t" + (m.source == null ? "" : m.source.getName()));
        }
        return out.toArray(new String[0]);
    }

    public static String ping(String s) { return "pong:" + s; }

    /** A round trip through the C side, for the tests: the engine's version, or "" when the natives of Native are
     *  not registered (which is the case in a plain JVM, and a bug in a running client). */
    public static String nativeCheck() {
        try { return Native.gameVersion(); } catch (Throwable t) { return ""; }
    }
}

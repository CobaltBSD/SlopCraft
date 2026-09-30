/* Host - the Java entry points the C side calls (src/forge/forge_main.c), plus logging and mod error handling.
 * Every entry point catches Throwable: a Java failure is logged and reported as a neutral result, never an exception
 * in the C caller. Failures inside a mod's code disable that mod (Host.disableMod). */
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

    /* failure in a callback of an object owned by a mod (block, item, tile entity, entity, gui...): attributes by the
     * registry namespace, or disables nothing when the owner is unknown (logged once per call site). */
    public static void fail(String ownerModId, String what, Throwable t) {
        SCModContainer m = ownerModId == null ? null : ModLoader.byId(ownerModId);
        if (m != null) { disableMod(m, what, t); return; }
        String key = what + ":" + (t == null ? "" : t.getClass().getName());
        if (reported.add(key)) { log(1, "forge: " + what); logThrowable(t); }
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
            ModLoader.construct();
            ModLoader.preInit();
            ModLoader.registries();
            return ModLoader.MODS.size();
        } catch (Throwable t) {
            log(1, "forge: mod loading failed");
            logThrowable(t);
            return -1;
        }
    }

    /** After the resource reload (models, textures, sounds): init, IMC, postInit, load complete. */
    public static void finishLoading() {
        // the full shim's resource reload listeners (IReloadableResourceManager), before init as in vanilla
        try { Class.forName("slopcraft.forge.client.SCResourceManager").getMethod("reloadIfNeeded").invoke(null); }
        catch (ClassNotFoundException e) { /* the loader-only shim has none */ }
        catch (Throwable t) { log(1, "forge: resource reload listeners: " + t); }
        try { ModLoader.finish(); } catch (Throwable t) { log(1, "forge: mod initialisation failed"); logThrowable(t); }
    }

    /** One line per mod for the Mods screen: modid \t name \t version \t authors \t description \t url \t state */
    public static String[] modList() {
        List<String> out = new ArrayList<>();
        for (SCModContainer m : ModLoader.MODS) {
            String state = m.disabled ? "errored: " + m.error : "loaded";
            out.add(m.modid + "\t" + m.getName() + "\t" + m.getVersion() + "\t" + m.metadata.getAuthorList() + "\t" + m.metadata.description.replace('\t', ' ') + "\t" + m.metadata.url + "\t" + state + "\t" + (m.source == null ? "" : m.source.getName()));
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

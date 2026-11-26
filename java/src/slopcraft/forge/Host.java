/* Host - the Java entry points the C side calls (src/forge/forge_main.c), plus logging and mod error handling.
 * Every entry point catches Throwable: a Java failure is logged and reported as a neutral result, never an exception
 * in the C caller. A failure inside a mod's code is that one call's (Host.modError); only a mod that cannot be
 * constructed is disabled (Host.disableMod). */
package slopcraft.forge;

import java.io.*;
import java.util.*;
import net.minecraftforge.fml.common.ModContainer;
import net.minecraftforge.fml.common.ProgressManager;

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
        // a registry full under Forge's own limit (ForgeRegistry.add: "Invalid id 4096 - maximum id range exceeded."):
        // FML halts the game there, and so does this once loading is over, rather than go on without the entry
        for (Throwable c = t; c != null; c = c.getCause() == c ? null : c.getCause()) {
            String msg = c.getMessage();
            if (msg != null && msg.contains("maximum id range exceeded")) {
                registryFull((m != null ? m.modid : "?") + ": " + msg);
                break;
            }
        }
    }

    /* ------------------------------------------------------------------ what stops the game after loading */

    private static final List<String> SEVERE = new ArrayList<>();

    /** a registry entry Forge's registry refused for want of ids: the game stops after loading (haltReport) */
    static void registryFull(String what) {
        synchronized (SEVERE) { if (SEVERE.size() < 32) SEVERE.add(what); }
        log(2, "forge: " + what + " - the registry is full; the game will stop when loading is over, as FML halts it");
    }

    /** What FMLClientHandler shows instead of the main menu, or null: the lines of FML's GuiModsMissing (one mod
     *  whose requirements are not met) or GuiMultipleModsErrored (several), ready to draw, after "missing"; or
     *  "severe" and what made a registry overflow, which FML's haltGame turns into a crash report. Built when the C
     *  side asks, once the language is loaded: the text is FML's own lines (fml.messages.*), in the game's language. */
    public static String[] haltReport() {
        try {
            List<String> out = new ArrayList<>();
            if (ModLoader.halted()) {
                out.add("missing");
                boolean many = ModLoader.MISSING.size() > 1;
                if (many) {
                    out.add(tr("fml.messages.mod.missing.dependencies.multiple", "Some mods are missing mods they depends on."));
                    out.add(tr("fml.messages.mod.missing.dependencies.multiple.issues", "You must include the right dependencies for the following mods:"));
                }
                for (Map.Entry<SCModContainer, List<String[]>> e : ModLoader.MISSING.entrySet()) {
                    String name = "\u00a7l" + e.getKey().getName() + "\u00a7r";
                    out.add(many ? name + ":" : tr("fml.messages.mod.missing.dependencies.compatibility", "You must include the right dependencies for %s:", name));
                    for (String[] x : e.getValue()) {
                        SCModContainer had = ModLoader.byId(x[0]);
                        String depName = had != null ? had.getName() : x[0];
                        String reason = x[2].isEmpty() ? tr("fml.messages.mod.missing.dependencies.missing", "missing")
                                                       : tr("fml.messages.mod.missing.dependencies.you.have", "you have %s", x[2]);
                        String info = String.format("\u00a7l%s \u00a7r%s (%s)", depName, friendlyRange(x[1]), reason);
                        out.add((many ? "  " : "") + (x[3].equals("1") ? tr("fml.messages.mod.missing.dependencies.requires", "Requires %s", info)
                                                                         : tr("fml.messages.mod.missing.dependencies.compatible.with", "Only compatible with %s", info)));
                    }
                }
                return out.toArray(new String[0]);
            }
            synchronized (SEVERE) {
                if (SEVERE.isEmpty()) return null;
                out.add("severe");
                out.addAll(SEVERE);
            }
            return out.toArray(new String[0]);
        } catch (Throwable t) {
            logThrowable(t);
            return null;
        }
    }

    private static String tr(String key, String english, Object... args) {
        String s = null;
        try { if (net.minecraft.client.resources.I18n.hasKey(key)) s = net.minecraft.client.resources.I18n.format(key, args); }
        catch (Throwable t) { s = null; }
        return s != null ? s : String.format(english, args);
    }

    /** VersionRange.toStringFriendly: "[3.1.9,)" is "3.1.9 or above", as FML's GuiModsMissing says it */
    static String friendlyRange(String range) {
        String r = range == null ? "" : range.trim();
        if (r.isEmpty()) return tr("fml.messages.version.restriction.any", "any");
        if (!r.startsWith("[") && !r.startsWith("(")) return r;          // a recommended version: itself
        StringBuilder b = new StringBuilder();
        for (int i = 0; i < r.length(); ) {
            char open = r.charAt(i);
            int close = -1;
            for (int k = i + 1; k < r.length(); k++) if (r.charAt(k) == ']' || r.charAt(k) == ')') { close = k; break; }
            if (close < 0) return r;
            String body = r.substring(i + 1, close);
            int comma = body.indexOf(',');
            String lo = (comma < 0 ? body : body.substring(0, comma)).trim(), hi = (comma < 0 ? body : body.substring(comma + 1)).trim();
            boolean li = open == '[', hiInc = r.charAt(close) == ']';
            String one;
            if (lo.isEmpty() && hi.isEmpty()) one = tr("fml.messages.version.restriction.any", "any");
            else if (!lo.isEmpty() && !hi.isEmpty()) {
                if (lo.equals(hi)) one = lo;
                else if (li && hiInc) one = tr("fml.messages.version.restriction.bounded.inclusive", "between %s and %s (inclusive)", lo, hi);
                else if (li) one = tr("fml.messages.version.restriction.bounded.upperexclusive", "%s or above, and below %s", lo, hi);
                else if (hiInc) one = tr("fml.messages.version.restriction.bounded.lowerexclusive", "above %s, and %s or below", lo, hi);
                else one = tr("fml.messages.version.restriction.bounded.exclusive", "between %s and %s (exclusive)", lo, hi);
            } else if (!lo.isEmpty()) one = li ? tr("fml.messages.version.restriction.lower.inclusive", "%s or above", lo)
                                               : tr("fml.messages.version.restriction.lower.exclusive", "above %s", lo);
            else one = hiInc ? tr("fml.messages.version.restriction.upper.inclusive", "%s or below", hi)
                             : tr("fml.messages.version.restriction.upper.exclusive", "below %s", hi);
            if (b.length() > 0) b.append(", ");
            b.append(one);
            i = close + 1;
            while (i < r.length() && (r.charAt(i) == ',' || r.charAt(i) == ' ')) i++;
        }
        return b.toString();
    }

    /* SC_TIMELOG (the C side's start-up marks): how long each part of the loading took on the Java side, and the
     * heap after it (Runtime: used / committed) */
    private static final boolean TIMELOG = System.getenv("SC_TIMELOG") != null;
    private static long markTime;

    static void mark(String what) {
        if (!TIMELOG) return;
        long now = System.nanoTime();
        if (markTime != 0 && what != null) {
            Runtime rt = Runtime.getRuntime();
            log(0, String.format("startup: java: %s %d ms (heap %d / %d MB)", what, (now - markTime) / 1000000,
                                 (rt.totalMemory() - rt.freeMemory()) >> 20, rt.totalMemory() >> 20));
        }
        markTime = now;
    }

    /* ------------------------------------------------------------------ lifecycle (called from C) */
    /** Discovers and constructs the mods in <gameDir>/mods and runs pre-initialisation plus the registry events.
     *  Returns the number of mods loaded (0: nothing to do). */
    public static int boot(String gameDirPath, String rootPath) {
        clientThread = Thread.currentThread();
        mark(null);
        try {
            gameDir = new File(gameDirPath);
            root = new File(rootPath);
            configDir = new File(gameDir, "config");
            // the mods' access transformers (FMLAT), before vanilla's classes are defined: the full shim has them
            try { Class.forName("slopcraft.forge.ModAccessTransformer").getMethod("install", File.class).invoke(null, new File(gameDir, "mods")); }
            catch (ClassNotFoundException e) { /* the loader-only shim */ }
            catch (Throwable t) { log(1, "forge: mod access transformers: " + t); }
            mark("access transformers");
            // FMLDeobfTweaker's remapper setup, the tables mods read (the full shim: slopcraft.forge.NotchNames)
            try { Class.forName("slopcraft.forge.NotchNames").getMethod("fillRemapper").invoke(null); }
            catch (ClassNotFoundException e) { /* the loader-only shim */ }
            catch (Throwable t) { log(1, "forge: FMLDeobfuscatingRemapper: " + t); }
            mark("deobfuscation tables");
            // Minecraft.init, before Bootstrap.register: ImageIO reads a stream without a temporary file on disk for
            // each image (a mod that decodes its sprites itself - IndustrialCraft's sheets - reads many)
            try { javax.imageio.ImageIO.setUseCache(false); } catch (Throwable t) { /* a JRE without java.desktop */ }
            Registrar.importVanilla();
            mark("vanilla's registries (Bootstrap)");
            // Loader.loadMods: FML's "Loading" bar, the top one on the loading screen until loadingComplete
            loadingBar = ProgressManager.push("Loading", 7);
            loadingBar.step("Constructing Mods");
            int n = ModLoader.discover(new File(gameDir, "mods"));
            mark("discovery");
            if (n == 0) { loadingComplete(); return 0; }
            // FMLClientHandler.beginMinecraftLoading: Loader.loadMods threw MissingModsException - no mod is
            // constructed, the bus is shut down, and the error screen comes up once the game has loaded
            if (ModLoader.halted()) { loadingComplete(); return ModLoader.MODS.size(); }
            // the engine's GL context, the mods' too from here on (the full shim: slopcraft.forge.client.GLBridge),
            // as Forge's mods find the display made before they are constructed
            glBridge("init");
            ModLoader.construct();
            mark("construction");
            loadingStep("Initializing mods Phase 1");
            ModLoader.preInit();
            mark("pre-initialisation");
            ModLoader.registries();
            mark("registry events");
            loadingStep("Initializing Minecraft Engine");     // Loader.preinitializeMods
            return ModLoader.MODS.size();
        } catch (Throwable t) {
            log(1, "forge: mod loading failed");
            logThrowable(t);
            loadingComplete();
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

    private static ProgressManager.ProgressBar loadingBar;

    /** Loader.loadMods / initializeMods: the next of the "Loading" bar's seven steps */
    static void loadingStep(String message) {
        if (loadingBar != null) loadingBar.step(message);
    }

    /** finishLoading ran ModLoader.finish, and its load complete (ModLoader.complete) is still to come */
    private static boolean loadCompletePending;

    /** Loader.loadingComplete (from FMLClientHandler.finishMinecraftLoading): FMLLoadCompleteEvent, then the
     *  "Loading" bar is done. The C side calls it once the engine has baked the mods' models, the last of the
     *  loading - so the mods' load complete meets the models baked, as under Forge. */
    public static void loadingComplete() {
        if (loadCompletePending) {
            loadCompletePending = false;
            mark(null);
            try { ModLoader.complete(); mark("load complete"); } catch (Throwable t) { log(1, "forge: mod initialisation failed"); logThrowable(t); }
            glBridge("settle");
        }
        if (loadingBar == null) return;
        try { ProgressManager.pop(loadingBar); } catch (Throwable t) { logThrowable(t); }
        loadingBar = null;
    }

    /** After the resource reload (models, textures, sounds): init, IMC, postInit (load complete: loadingComplete). */
    public static void finishLoading() {
        // the full shim's resource reload listeners (IReloadableResourceManager), before init as in vanilla
        try { Class.forName("slopcraft.forge.client.SCResourceManager").getMethod("reloadIfNeeded").invoke(null); }
        catch (ClassNotFoundException e) { /* the loader-only shim has none */ }
        catch (Throwable t) { log(1, "forge: resource reload listeners: " + t); }
        if (ModLoader.halted()) return;       // FMLClientHandler.finishMinecraftLoading: hasError, nothing to do
        mark(null);
        try { ModLoader.finish(); loadCompletePending = true; mark("recipes, init, IMC, post-init"); } catch (Throwable t) { log(1, "forge: mod initialisation failed"); logThrowable(t); }
        glBridge("settle");
    }

    /** a free-text field of a mod line: no tabs, and its line breaks as U+001E (the Mods screen turns them back) */
    private static String field(Object o) {
        return o == null ? "" : String.valueOf(o).replace("\r\n", "\n").replace('\t', ' ').replace('\n', '\u001e');
    }

    /** One line per mod for the Mods screen (GuiModList's info panel):
     *  modid \t name \t version \t authors \t description \t url \t state \t file
     *  \t credits \t logoFile \t displayVersion \t parent \t autogenerated (1 when there was no mcmod.info) */
    public static String[] modList() {
        List<String> out = new ArrayList<>();
        // a coremod's own container (MixinBooter's) is in FML's mod list too
        for (ModContainer c : ModLoader.foreignContainers()) {
            try {
                File src = c.getSource();
                net.minecraftforge.fml.common.ModMetadata md = c.getMetadata();
                out.add(c.getModId() + "\t" + field(c.getName()) + "\t" + field(c.getVersion()) + "\t" + (md == null ? "" : field(md.getAuthorList()))
                        + "\t" + (md == null ? "" : field(md.description)) + "\t" + (md == null ? "" : field(md.url)) + "\tloaded\t" + (src == null ? "" : src.getName())
                        + "\t" + (md == null ? "" : field(md.credits)) + "\t" + (md == null ? "" : field(md.logoFile)) + "\t" + field(c.getDisplayVersion())
                        + "\t" + (md == null ? "" : field(md.parent)) + "\t" + (md == null || md.autogenerated ? "1" : "0"));
            } catch (Throwable t) { /* a container that cannot describe itself is left off the list */ }
        }
        for (SCModContainer m : ModLoader.MODS) {
            String state = m.disabled ? "errored: " + m.error
                           : ModLoader.MISSING.containsKey(m) ? "errored: requires mods that are not installed (see the log)"
                           : ModLoader.halted() ? "not loaded: another mod's requirements are not met" : "loaded";
            String desc = m.metadata.description;
            if (!m.disabled && m.errors > 0) desc = m.errors + " error(s) in its code (see the log), the first: " + m.firstError + ".\n\n" + desc;
            out.add(m.modid + "\t" + field(m.getName()) + "\t" + field(m.getVersion()) + "\t" + field(m.metadata.getAuthorList()) + "\t" + field(desc)
                    + "\t" + field(m.metadata.url) + "\t" + field(state) + "\t" + (m.source == null ? "" : m.source.getName())
                    + "\t" + field(m.metadata.credits) + "\t" + field(m.metadata.logoFile) + "\t" + field(m.getDisplayVersion())
                    + "\t" + field(m.metadata.parent) + "\t" + (m.metadata.autogenerated ? "1" : "0"));
        }
        // Loader.disableRequestedMods' mods: ModState.DISABLED, which GuiModList lists in red as "DISABLED"
        for (SCModContainer m : ModLoader.OFF)
            out.add(m.modid + "\t" + field(m.getName()) + "\t" + field(m.getVersion()) + "\t" + field(m.metadata.getAuthorList()) + "\t" + field(m.metadata.description)
                    + "\t" + field(m.metadata.url) + "\tdisabled\t" + (m.source == null ? "" : m.source.getName())
                    + "\t" + field(m.metadata.credits) + "\t" + field(m.metadata.logoFile) + "\t" + field(m.getDisplayVersion())
                    + "\t" + field(m.metadata.parent) + "\t" + (m.metadata.autogenerated ? "1" : "0"));
        // the jars refused for their class files (built for a Java newer than 8): each mod mcmod.info names in it,
        // or the file itself, with the reason as its state
        for (Map.Entry<File, String> e : SkippedJars.refused().entrySet()) {
            File f = e.getKey();
            List<String[]> mods = refusedMods(f);
            if (mods.isEmpty()) mods.add(new String[] {f.getName(), f.getName(), ""});
            for (String[] m : mods)
                out.add(m[0] + "\t" + field(m[1]) + "\t" + field(m[2]) + "\t\t" + field("Not loaded: " + e.getValue() + ".") + "\t\t"
                        + field("errored: " + e.getValue()) + "\t" + f.getName() + "\t\t\t" + field(m[2]) + "\t\t1");
        }
        return out.toArray(new String[0]);
    }

    /** {modid, name, version} of each mod a refused jar's mcmod.info names (it is never scanned or loaded) */
    private static List<String[]> refusedMods(File jar) {
        List<String[]> out = new ArrayList<>();
        try (java.util.jar.JarFile jf = new java.util.jar.JarFile(jar)) {
            java.util.jar.JarEntry e = jf.getJarEntry("mcmod.info");
            if (e == null) return out;
            com.google.gson.JsonElement j;
            try (InputStream in = jf.getInputStream(e)) { j = new com.google.gson.JsonParser().parse(new String(ModLoader.readAll(in), "UTF-8")); }
            com.google.gson.JsonArray list = j.isJsonArray() ? j.getAsJsonArray()
                : j.isJsonObject() && j.getAsJsonObject().has("modList") ? j.getAsJsonObject().getAsJsonArray("modList") : null;
            if (list != null) for (com.google.gson.JsonElement el : list) {
                if (!el.isJsonObject() || !el.getAsJsonObject().has("modid")) continue;
                com.google.gson.JsonObject o = el.getAsJsonObject();
                String id = o.get("modid").getAsString();
                out.add(new String[] {id, o.has("name") ? o.get("name").getAsString() : id, o.has("version") ? o.get("version").getAsString() : ""});
            }
        } catch (Exception ex) { /* the file stands for itself */ }
        return out;
    }

    public static String ping(String s) { return "pong:" + s; }

    /** A round trip through the C side, for the tests: the engine's version, or "" when the natives of Native are
     *  not registered (which is the case in a plain JVM, and a bug in a running client). */
    public static String nativeCheck() {
        try { return Native.gameVersion(); } catch (Throwable t) { return ""; }
    }
}

/* ModLoader - FML's Loader / ModDiscoverer / LoadController, written from scratch for SlopCraft.
 *
 * discover: every *.jar / *.zip in <gamedir>/mods is scanned without loading classes (ClassScanner); @Mod classes
 *   become mods, mcmod.info supplies metadata, and the other annotations Forge acts on (EventBusSubscriber,
 *   Mod.Instance, Mod.Metadata, SidedProxy, Config, ObjectHolder, CapabilityInject) go into the ASMDataTable.
 * sort: mods are ordered by their "dependencies" (required-after / after / before / required-before), keeping the
 *   discovery order (jar name, then class name) where the rules allow. A mod whose required mods are missing (or
 *   not in a version it accepts) stops the loading as FML's MissingModsException does: no mod is constructed, and
 *   the game shows FML's missing mods screen (Host.haltReport).
 * construct -> preInit -> registries (RegistryEvent.NewRegistry, Register<T> per registry, object holders) ->
 *   ModelRegistryEvent; after the resources are loaded: Register<IRecipe> -> init -> IMC -> postInit; after the
 *   engine's model bake: loadComplete.
 */
package slopcraft.forge;

import java.io.*;
import java.lang.reflect.*;
import java.net.URL;
import java.net.URLClassLoader;
import java.util.*;
import java.util.jar.*;
import com.google.gson.*;
import net.minecraftforge.common.MinecraftForge;
import net.minecraftforge.common.config.ConfigManager;
import net.minecraftforge.fml.common.*;
import net.minecraftforge.fml.common.discovery.ASMDataTable;
import net.minecraftforge.fml.common.event.*;

public final class ModLoader {
    private ModLoader() {}
    public static final List<SCModContainer> MODS = new ArrayList<>();
    /** the mods Loader.disableRequestedMods switched off ("modid=false" in config/fmlModState.properties, or in the
     *  fml.modStates property): ModState.DISABLED - in Loader.getModList, never constructed, never sent an event,
     *  not in getActiveModList, isModLoaded false, and not "installed" to another mod's requirements */
    public static final List<SCModContainer> OFF = new ArrayList<>();
    /** the loaded mods, for the parts of the layer that walk them (Registrar gives the engine their jars) */
    public static List<SCModContainer> containers() { return MODS; }
    public static final SCModContainer MINECRAFT = new SCModContainer("minecraft", null, null, null);
    public static final SCModContainer FORGE = new SCModContainer("forge", null, null, null);
    public static ClassLoader classLoader = ModLoader.class.getClassLoader();
    public static final ASMDataTable asmData = new ASMDataTable();
    public static LoaderState state = LoaderState.NOINIT;
    static final List<File> jars = new ArrayList<>();
    public static List<File> jarFiles() { return Collections.unmodifiableList(jars); }
    /* per jar: the scanned classes (for per-mod annotation processing) */
    static final Map<File, List<ClassScanner.Info>> jarClasses = new LinkedHashMap<>();
    static final Map<String, File> classSource = new HashMap<>();

    static {
        MINECRAFT.metadata.name = "Minecraft";
        MINECRAFT.metadata.version = "1.12.2";
        FORGE.metadata.name = "Minecraft Forge (SlopCraft compatibility layer)";
        FORGE.metadata.version = "14.23.5.2860";
    }

    public static SCModContainer byId(String id) {
        if (id == null) return null;
        for (SCModContainer m : MODS) if (m.modid.equals(id)) return m;
        if (id.equals("mcp") || id.equals("FML")) return FORGE;
        if (id.equals("minecraft")) return MINECRAFT;
        if (id.equals("forge")) return FORGE;
        return null;
    }

    public static ModContainer containerFor(Object mod) {
        if (mod instanceof String) return byId((String) mod);
        for (SCModContainer m : MODS) if (m.instance == mod) return m;
        return null;
    }

    static final String MOD = "Lnet/minecraftforge/fml/common/Mod;";

    /** Loader.sortModList's verdict: each mod whose requirements are not met, with what it misses - {mod id, the
     *  version range it asks for or "", the installed version or "" when it is not there, "1" when required} */
    static final Map<SCModContainer, List<String[]>> MISSING = new LinkedHashMap<>();

    /** FML stopped loading mods (MissingModsException / MultipleModsErrored): nothing is constructed */
    public static boolean halted() { return !MISSING.isEmpty(); }

    /** whether version is in a Maven version range as FML's VersionRange reads one: "[1.0,2.0)", "[1.2]", several
     *  of them joined by commas, or a bare version (a recommendation: any version does) */
    static boolean versionIn(String range, String version) {
        if (range == null || range.trim().isEmpty() || version == null) return true;
        String r = range.trim();
        if (!r.startsWith("[") && !r.startsWith("(")) return true;
        boolean any = false;
        for (int i = 0; i < r.length(); ) {
            char open = r.charAt(i);
            int close = -1;
            for (int k = i + 1; k < r.length(); k++) if (r.charAt(k) == ']' || r.charAt(k) == ')') { close = k; break; }
            if ((open != '[' && open != '(') || close < 0) return true;      // not a range FML could parse either
            String body = r.substring(i + 1, close);
            int comma = body.indexOf(',');
            String lo = (comma < 0 ? body : body.substring(0, comma)).trim(), hi = (comma < 0 ? body : body.substring(comma + 1)).trim();
            boolean in = true;
            if (!lo.isEmpty()) { int c = compareVersions(version, lo); in = c > 0 || (c == 0 && open == '['); }
            if (in && !hi.isEmpty()) { int c = compareVersions(version, hi); in = c < 0 || (c == 0 && r.charAt(close) == ']'); }
            any |= in;
            i = close + 1;
            while (i < r.length() && (r.charAt(i) == ',' || r.charAt(i) == ' ')) i++;
        }
        return any;
    }

    /** ComparableVersion's order, near enough: numbers as numbers, separators '.' and '-', a qualifier below a number */
    static int compareVersions(String a, String b) {
        String[] x = a.trim().split("[.\\-_]"), y = b.trim().split("[.\\-_]");
        for (int i = 0; i < Math.max(x.length, y.length); i++) {
            String p = i < x.length ? x[i] : "0", q = i < y.length ? y[i] : "0";
            boolean pn = !p.isEmpty() && p.chars().allMatch(Character::isDigit), qn = !q.isEmpty() && q.chars().allMatch(Character::isDigit);
            int c;
            if (pn && qn) c = new java.math.BigInteger(p).compareTo(new java.math.BigInteger(q));
            else if (pn != qn) c = pn ? 1 : -1;
            else c = p.compareToIgnoreCase(q);
            if (c != 0) return c;
        }
        return 0;
    }

    /* ------------------------------------------------------------------ discovery */
    static int discover(File modsDir) throws IOException {
        state = LoaderState.LOADING;
        File[] files = modsDir.listFiles();
        if (files == null) return 0;
        Arrays.sort(files, Comparator.comparing(File::getName));
        List<SCModContainer> found = new ArrayList<>();
        List<File> candidates = new ArrayList<>();
        for (File f : files) {
            String n = f.getName().toLowerCase(Locale.ROOT);
            if (f.isFile() && (n.endsWith(".jar") || n.endsWith(".zip")) && !SkippedJars.skipped(f)) candidates.add(f);
        }
        // coremods first: their transformers have to be in place before any mod (or game) class is defined - the C
        // side had Coremods load them as the JVM came up, and this is the list of jars that hold mods
        for (File f : Coremods.modJars(candidates, modsDir)) {
            try {
                found.addAll(scanJar(f));
            } catch (Exception e) {
                Host.log(1, "forge: could not read " + f.getName() + ": " + e);
            }
        }
        if (found.isEmpty() && Coremods.MOD_CONTAINERS.isEmpty()) {
            if (!jars.isEmpty()) Host.log(0, "forge: no @Mod classes in " + jars.size() + " jar(s) in " + modsDir);
            return 0;
        }
        URL[] urls = new URL[jars.size()];
        for (int i = 0; i < urls.length; i++) urls[i] = jars.get(i).toURI().toURL();
        ClassLoader own = ModLoader.class.getClassLoader();
        if (own instanceof net.minecraft.launchwrapper.LaunchClassLoader) {
            // the game class loader, as under FML: the mods go on it, so Forge's own code finds them by name
            net.minecraft.launchwrapper.LaunchClassLoader lcl = (net.minecraft.launchwrapper.LaunchClassLoader) own;
            for (URL u : urls) lcl.addURL(u);
            classLoader = own;
            // FML's ModAPITransformer (@Optional): the full shim has it, the loader-only one does not
            try {
                Class.forName("slopcraft.forge.OptionalStripper", false, lcl);
                lcl.registerTransformer("slopcraft.forge.OptionalStripper");
            } catch (ClassNotFoundException e) { /* the loader-only shim */ }
        } else {
            classLoader = new URLClassLoader(urls, own);
        }
        Thread.currentThread().setContextClassLoader(classLoader);
        Coremods.makeContainers();          // before the sort: a mod may require a coremod's container (MixinBooter)
        sort(found);
        return MODS.size() + OFF.size() + Coremods.FOREIGN.size();
    }

    private static List<SCModContainer> scanJar(File f) throws IOException {
        List<SCModContainer> mods = new ArrayList<>();
        List<ClassScanner.Info> classes = new ArrayList<>();
        JsonArray info = null;
        try (JarFile jf = new JarFile(f)) {
            List<JarEntry> entries = Collections.list(jf.entries());
            entries.sort(Comparator.comparing(JarEntry::getName));
            for (JarEntry e : entries) {
                String name = e.getName();
                if (name.equals("mcmod.info")) {
                    try (InputStream is = jf.getInputStream(e)) {
                        JsonElement j = new JsonParser().parse(new String(readAll(is), "UTF-8"));
                        if (j.isJsonArray()) info = j.getAsJsonArray();
                        else if (j.isJsonObject() && j.getAsJsonObject().has("modList")) info = j.getAsJsonObject().getAsJsonArray("modList");
                    } catch (Exception ex) {
                        Host.log(1, "forge: bad mcmod.info in " + f.getName() + ": " + ex);
                    }
                }
                if (!name.endsWith(".class") || name.startsWith("META-INF/")) continue;
                ClassScanner.Info ci;
                try (InputStream is = jf.getInputStream(e)) {
                    ci = ClassScanner.scan(readAll(is));
                } catch (Exception ex) {
                    continue;
                }
                classes.add(ci);
                classSource.put(ci.className(), f);
                recordAnnotations(f, ci);
                ClassScanner.Annotation mod = ci.annotation(MOD);
                if (mod != null) {
                    String modid = mod.str("modid", null);
                    if (modid == null || modid.isEmpty()) { Host.log(1, "forge: @Mod without modid in " + ci.className()); continue; }
                    mods.add(new SCModContainer(modid, ci.className(), f, mod));
                }
            }
        }
        jars.add(f);
        jarClasses.put(f, classes);
        if (info != null) {
            for (SCModContainer m : mods) {
                for (JsonElement el : info) {
                    if (!el.isJsonObject()) continue;
                    JsonObject o = el.getAsJsonObject();
                    if (!o.has("modid") || !m.modid.equals(o.get("modid").getAsString())) continue;
                    applyMetadata(m, o);
                }
            }
        }
        return mods;
    }

    private static void applyMetadata(SCModContainer m, JsonObject o) {
        ModMetadata md = m.metadata;
        boolean useMeta = m.modAnnotation.bool("useMetadata", false);
        md.autogenerated = false;
        if (o.has("name") && (useMeta || md.name.equals(m.modid))) md.name = o.get("name").getAsString();
        if (o.has("version") && (useMeta || md.version.isEmpty())) md.version = o.get("version").getAsString();
        if (o.has("description")) md.description = o.get("description").getAsString();
        if (o.has("url")) md.url = o.get("url").getAsString();
        if (o.has("credits")) md.credits = o.get("credits").getAsString();
        if (o.has("logoFile")) md.logoFile = o.get("logoFile").getAsString();
        if (o.has("updateUrl")) md.updateUrl = o.get("updateUrl").getAsString();
        if (o.has("parent")) md.parent = o.get("parent").getAsString();   // GuiModList lists it under that mod
        JsonElement authors = o.has("authorList") ? o.get("authorList") : o.get("authors");
        if (authors != null && authors.isJsonArray()) for (JsonElement a : authors.getAsJsonArray()) md.authorList.add(a.getAsString());
        // FMLModContainer.bindMetadata: mcmod.info's dependency lists stand instead of the annotation's when the file
        // says "useDependencyInformation" and the @Mod does not say useMetadata = false (Underground Biomes': it
        // orders itself after IndustrialCraft and two others, and requires nothing). Each entry is "modid" or
        // "modid@versionRange" (Mekanism's "forge@[14.23.5.2768,)"), as FML's MetadataCollection reads them.
        Object um = m.modAnnotation.get("useMetadata");
        boolean overrides = um instanceof Boolean && !(Boolean) um;
        if (!overrides && o.has("useDependencyInformation") && o.get("useDependencyInformation").getAsBoolean()) {
            m.required.clear(); m.requiredAfter.clear(); m.after.clear(); m.before.clear();
            m.versions.clear(); m.requiredVersions.clear();
            for (String[] list : new String[][] {{"requiredMods", "r"}, {"dependencies", "a"}, {"dependants", "b"}}) {
                if (!o.has(list[0]) || !o.get(list[0]).isJsonArray()) continue;
                for (JsonElement d : o.getAsJsonArray(list[0])) {
                    String s = d.getAsString(), id = idOf(s);
                    int at = s.indexOf('@');
                    if (id.isEmpty()) continue;
                    if (at >= 0) m.versions.put(id, s.substring(at + 1).trim());
                    if (list[1].equals("r")) { m.required.add(id); if (at >= 0) m.requiredVersions.put(id, s.substring(at + 1).trim()); }
                    else if (list[1].equals("a")) m.after.add(id);
                    else m.before.add(id);
                }
            }
        }
    }

    /** the mod id of a dependency entry, without its "@versionRange" */
    static String idOf(String dep) {
        int at = dep.indexOf('@');
        return (at >= 0 ? dep.substring(0, at) : dep).trim();
    }

    private static final Map<File, net.minecraftforge.fml.common.discovery.ModCandidate> CANDIDATES = new HashMap<>();

    private static void recordAnnotations(File jar, ClassScanner.Info ci) {
        String cn = ci.className();
        net.minecraftforge.fml.common.discovery.ModCandidate c = CANDIDATES.computeIfAbsent(jar,
            j -> new net.minecraftforge.fml.common.discovery.ModCandidate(j, j, net.minecraftforge.fml.common.discovery.ContainerType.JAR));
        for (ClassScanner.Annotation a : ci.annotations) asmData.addASMData(c, descToName(a.desc), cn, cn, Compat.asmValues(a.values));
        for (ClassScanner.Member f : ci.fields) for (ClassScanner.Annotation a : f.annotations) asmData.addASMData(c, descToName(a.desc), cn, f.name, Compat.asmValues(a.values));
        for (ClassScanner.Member m : ci.methods) for (ClassScanner.Annotation a : m.annotations) asmData.addASMData(c, descToName(a.desc), cn, m.name + m.desc, Compat.asmValues(a.values));
        // ASMModParser.sendToTable: each interface the class implements, under its internal name, the class's internal
        // name with it (a mod looks its implementations up as getAll("its/own/Interface"))
        if (ci.interfaces != null) for (String i : ci.interfaces) asmData.addASMData(c, i, ci.name, null, null);
    }

    static String descToName(String desc) { return desc.substring(1, desc.length() - 1).replace('/', '.'); }

    static byte[] readAll(InputStream is) throws IOException {
        ByteArrayOutputStream bo = new ByteArrayOutputStream();
        byte[] b = new byte[16384];
        int n;
        while ((n = is.read(b)) > 0) bo.write(b, 0, n);
        return bo.toByteArray();
    }

    /* ------------------------------------------------------------------ ordering */
    /** Loader.disableRequestedMods: config/fmlModState.properties (read as UTF-8), then the system property
     *  fml.modStates over it ("id=state" pairs split at ';' and ':'); each state that names a mod sets its enabled
     *  state to Boolean.parseBoolean(state), and a name that is no mod is passed over. A mod switched off moves from
     *  byId to OFF (FMLModContainer.registerBus refuses it, LoadController.buildModList makes it DISABLED), so
     *  sortModList, which walks the active mods, neither checks its requirements nor counts it as installed. */
    private static void disableRequestedMods(Map<String, SCModContainer> byId) {
        Map<String, String> states = new HashMap<>();
        File file = new File(Host.configDir(), "fmlModState.properties");
        if (file.exists() && file.isFile()) {
            Properties p = new Properties();
            try (Reader in = new InputStreamReader(new FileInputStream(file), java.nio.charset.StandardCharsets.UTF_8)) {
                p.load(in);
            } catch (Exception e) {
                Host.log(0, "forge: an error occurred reading the fmlModState.properties file: " + e);
            }
            for (String k : p.stringPropertyNames()) states.put(k, p.getProperty(k));
        }
        // Splitter.on(CharMatcher.anyOf(";:")).omitEmptyStrings().trimResults().withKeyValueSeparator("=")
        for (String s : System.getProperty("fml.modStates", "").split("[;:]")) {
            s = s.trim();
            if (s.isEmpty()) continue;
            int eq = s.indexOf('=');
            if (eq < 0 || s.indexOf('=', eq + 1) >= 0) throw new IllegalArgumentException("fml.modStates: not a key=value pair: " + s);
            states.put(s.substring(0, eq).trim(), s.substring(eq + 1).trim());
        }
        for (Map.Entry<String, String> e : states.entrySet()) {
            SCModContainer m = byId.get(e.getKey());
            if (m == null) continue;
            boolean enabled = Boolean.parseBoolean(e.getValue());
            Host.log(0, "forge: setting mod " + e.getKey() + " to enabled state " + enabled);
            if (enabled) continue;
            Host.log(1, "forge: mod " + e.getKey() + " has been disabled through configuration");   // buildModList
            byId.remove(e.getKey());
            OFF.add(m);
        }
    }

    private static void sort(List<SCModContainer> found) {
        Map<String, SCModContainer> byId = new LinkedHashMap<>();
        for (SCModContainer m : found) {
            if (byId.containsKey(m.modid)) { Host.log(1, "forge: duplicate mod id " + m.modid + " in " + m.source.getName() + "; ignored"); continue; }
            /* a Lua mod of the same id is loaded already, and it owns every "<id>:" name: the Forge mod's blocks,
             * items, entities and dimensions would each be refused or be taken for the Lua mod's */
            if (Registrar.engineModId(m.modid)) {
                Host.log(1, "forge: mod id " + m.modid + " (" + m.source.getName() + ") is a Lua mod's too; the Forge mod is not loaded"
                            + " (FML refuses two mods of one id)");
                continue;
            }
            byId.put(m.modid, m);
        }
        disableRequestedMods(byId);
        /* Loader.sortModList: every mod's required mods are installed, and each mod it names that is installed has a
         * version it accepts. When one is not, FML loads none of the mods - MissingModsException (or, for more than
         * one mod, MultipleModsErrored) comes before any is constructed, the event bus is shut down, and the game
         * comes up on GuiModsMissing and goes no further. So does this (Host.haltReport, the C side's
         * screen_mod_loading_error): leaving just that mod out would be a game FML never runs, with that mod's
         * blocks gone from every world it was in. */
        Map<String, String> installed = new HashMap<>();
        installed.put("minecraft", MINECRAFT.getVersion());
        installed.put("mcp", "9.42");
        for (String f : new String[] {"forge", "Forge", "FML"}) installed.put(f, FORGE.getVersion());
        for (ModContainer c : foreignContainers()) installed.put(c.getModId(), c.getVersion());
        for (SCModContainer m : byId.values()) installed.put(m.modid, m.getVersion());
        for (SCModContainer m : byId.values()) {
            Set<String> all = new LinkedHashSet<>(m.before);
            all.addAll(m.requiredAfter);
            all.addAll(m.after);
            all.addAll(m.required);
            List<String[]> missing = new ArrayList<>();
            for (String dep : all) {
                if (dep.equals("*")) continue;
                boolean req = m.required.contains(dep);
                String cur = installed.get(dep), range = m.versions.get(dep);
                if (!req && cur == null) continue;
                if (cur == null || !versionIn(range, cur)) missing.add(new String[] {dep, range == null ? "" : range, cur == null ? "" : cur, req ? "1" : "0"});
            }
            if (missing.isEmpty()) continue;
            MISSING.put(m, missing);
            StringBuilder b = new StringBuilder();
            for (String[] x : missing)
                b.append(' ').append(x[0]).append(x[1].isEmpty() ? "" : "@" + x[1]).append(x[2].isEmpty() ? " (missing)" : " (installed: " + x[2] + ")");
            Host.log(2, "forge: the mod " + m.modid + " (" + m.getName() + ") requires mods that are not installed, or not in a version it accepts:" + b);
        }
        if (!MISSING.isEmpty())
            Host.log(2, "forge: as FML does, no mod is loaded: the game stops on FML's missing mods screen (install the mods it names, or remove "
                        + MISSING.keySet().iterator().next().getName() + (MISSING.size() > 1 ? " and the others" : "") + ")");
        List<SCModContainer> list = new ArrayList<>(byId.values());
        Map<SCModContainer, Set<SCModContainer>> preds = new HashMap<>();
        for (SCModContainer m : list) preds.put(m, new LinkedHashSet<>());
        for (SCModContainer m : list) {
            List<String> afters = new ArrayList<>(m.requiredAfter);
            afters.addAll(m.after);
            for (String a : afters) {
                if (a.equals("*")) { for (SCModContainer o : list) if (o != m && !o.after.contains("*")) preds.get(m).add(o); continue; }
                SCModContainer o = byId.get(a);
                if (o != null && o != m) preds.get(m).add(o);
            }
            for (String b : m.before) {
                if (b.equals("*")) { for (SCModContainer o : list) if (o != m && !o.before.contains("*")) preds.get(o).add(m); continue; }
                SCModContainer o = byId.get(b);
                if (o != null && o != m) preds.get(o).add(m);
            }
        }
        /* Kahn's algorithm, always taking the earliest-discovered ready mod */
        List<SCModContainer> out = new ArrayList<>();
        Set<SCModContainer> done = new HashSet<>();
        while (out.size() < list.size()) {
            SCModContainer pick = null;
            for (SCModContainer m : list) {
                if (done.contains(m)) continue;
                boolean ready = true;
                for (SCModContainer p : preds.get(m)) if (!done.contains(p)) { ready = false; break; }
                if (ready) { pick = m; break; }
            }
            if (pick == null) {
                StringBuilder b = new StringBuilder();
                for (SCModContainer m : list) if (!done.contains(m)) b.append(' ').append(m.modid);
                Host.log(1, "forge: dependency cycle between" + b + "; loading them in discovery order");
                for (SCModContainer m : list) if (!done.contains(m)) { out.add(m); done.add(m); }
                break;
            }
            out.add(pick);
            done.add(pick);
        }
        for (int i = 0; i < out.size(); i++) out.get(i).order = i;
        MODS.addAll(out);
        StringBuilder b = new StringBuilder();
        for (SCModContainer m : MODS) b.append(' ').append(m.modid).append('@').append(m.getVersion());
        Host.log(0, "forge: " + MODS.size() + " mod(s):" + b);
    }

    /* ------------------------------------------------------------------ construction */
    static void construct() {
        state = LoaderState.CONSTRUCTING;
        // Minecraft.init's OpenGlHelper.initializeTextures, which comes before FMLClientHandler.beginMinecraftLoading
        // constructs the mods: a mod finds what the GL context offers from its constructor on - a proxy made there
        // (Ice and Fire's sky renderer, VertexBuffers) the buffer target OpenGlHelper.GL_ARRAY_BUFFER, which is 0
        // before (the GL rejects it: GL_INVALID_ENUM, and the buffers stay empty), and a pre-initialisation the
        // shaders (Avaritia makes its shader there, if shaders are)
        try { Class.forName("slopcraft.forge.Registrar").getMethod("initGl").invoke(null); }
        catch (ClassNotFoundException e) { /* the loader-only shim */ }
        catch (Throwable t) { Host.log(1, "forge: OpenGlHelper.initializeTextures: " + t); }
        Compat.injectCapabilities(asmData);
        // the coremods' own containers first, as FML lists them before the mods: MixinBooter's early mixins are
        // queued by then (its late ones come from a mixin into FML's LoadController, which this loader is instead of)
        Coremods.postForeign(new FMLConstructionEvent(classLoader, asmData, null));
        // LoadController.propogateStateMessage's bar: one step per mod, on the loading screen
        ProgressManager.ProgressBar bar = ProgressManager.push(description(FMLConstructionEvent.class), MODS.size(), true);
        for (SCModContainer m : MODS) {
            bar.step(m.getName());
            Loader.instance().setActiveModContainer(m);
            try {
                m.modClass = Class.forName(m.className, true, classLoader);
                for (Class<?> c = m.modClass; c != null && c != Object.class; c = c.getSuperclass()) {
                    for (Method meth : c.getDeclaredMethods()) {
                        if (!meth.isAnnotationPresent(Mod.EventHandler.class)) continue;
                        if (meth.getParameterCount() != 1 || !FMLEvent.class.isAssignableFrom(meth.getParameterTypes()[0])) continue;
                        meth.setAccessible(true);
                        m.handlers.add(meth);
                    }
                }
                Constructor<?> ctor = m.modClass.getDeclaredConstructor();
                ctor.setAccessible(true);
                m.instance = ctor.newInstance();
                fingerprints(m);
                injectProxies(m);
                injectInstances(m);
                subscribeAutomatic(m);
                networkMod(m);
                Compat.loadConfig(asmData, m.modid, jarClasses.get(m.source));
            } catch (Throwable t) {
                Throwable c = t instanceof InvocationTargetException ? t.getCause() : t;
                Host.disableMod(m, "could not be constructed", c);
            }
            Loader.instance().setActiveModContainer(null);
        }
        ProgressManager.pop(bar);
        for (SCModContainer m : MODS) m.dispatch(new FMLConstructionEvent());
        ObjectHolders.find(asmData);
        // the scanned classes were for the mods' @Config classes, read above; what the rest of the loading needs of
        // them is in the ASMDataTable (FML's discoverer keeps no more than that either)
        jarClasses.clear();
    }

    /** FMLModContainer.constructMod's certificate check: the fingerprints (SHA-1 of each certificate, as
     *  CertificateHelper makes them) of the certificates the mod's class is signed with in its jar, against @Mod's
     *  certificateFingerprint; FMLFingerprintViolationEvent to the mod unless one matches - a mod that names none
     *  gets it too, as under FML. [fgmisc] */
    private static void fingerprints(SCModContainer m) {
        java.util.List<String> fps = new java.util.ArrayList<>();
        java.security.cert.Certificate[] certs = null;
        if (m.source != null && m.source.isFile()) {
            try (java.util.jar.JarFile jar = new java.util.jar.JarFile(m.source, true)) {
                java.util.jar.JarEntry e = jar.getJarEntry(m.className.replace('.', '/') + ".class");
                if (e != null) {
                    try (java.io.InputStream in = jar.getInputStream(e)) {
                        byte[] buf = new byte[8192];
                        while (in.read(buf) >= 0) { /* the entry read to its end: its certificates are known then */ }
                    }
                    certs = e.getCertificates();
                }
            } catch (Exception ex) {
                Host.log(1, "forge: " + m.modid + "'s jar signature could not be read: " + ex);
            }
        }
        for (int i = 0; certs != null && i < certs.length; i++) {
            try {
                byte[] d = java.security.MessageDigest.getInstance("SHA-1").digest(certs[i].getEncoded());
                StringBuilder b = new StringBuilder();
                for (byte x : d) b.append("0123456789abcdef".charAt((x & 0xF0) >> 4)).append("0123456789abcdef".charAt(x & 0x0F));
                fps.add(b.toString());
            } catch (Exception ex) {
                fps.add("CERTIFICATE FINGERPRINT EXCEPTION");
            }
        }
        String expected = m.modAnnotation == null ? null : m.modAnnotation.str("certificateFingerprint", null);
        boolean present = false;
        if (expected != null && !expected.isEmpty()) {
            if (!fps.contains(expected))
                Host.log(m.source != null && m.source.isDirectory() ? 0 : 1, "forge: The mod " + m.modid + " is expecting signature " + expected
                         + " for source " + (m.source == null ? "?" : m.source.getName()) + ", however there is no signature matching that description");
            else present = true;
        }
        if (!present)
            m.dispatch(new net.minecraftforge.fml.common.event.FMLFingerprintViolationEvent(m.source != null && m.source.isDirectory(), m.source,
                com.google.common.collect.ImmutableSet.copyOf(fps), expected));
    }

    /** FMLModContainer.constructMod: NetworkRegistry.register(container, its class, @Mod acceptableRemoteVersions, the
     *  ASMDataTable) - the mod's NetworkModHolder, which FML's handshake checks the other side's mod list against
     *  (a @NetworkCheckHandler method, "*", a version range, or this version exactly). Through reflection: the
     *  loader-only shim has no NetworkModHolder. [fgmisc] */
    private static void networkMod(SCModContainer m) {
        try {
            Class<?> nr = Class.forName("net.minecraftforge.fml.common.network.NetworkRegistry", true, ModLoader.class.getClassLoader());
            Object inst = nr.getField("INSTANCE").get(null);
            Method reg = null;
            for (Method x : nr.getMethods()) if (x.getName().equals("register") && x.getParameterCount() == 4) reg = x;
            if (reg == null) return;
            String range = m.modAnnotation == null ? null : m.modAnnotation.str("acceptableRemoteVersions", null);
            reg.invoke(inst, m, m.modClass, range, asmData);
        } catch (Throwable t) {
            Host.log(1, "forge: the network checks of " + m.modid + " could not be set up: " + t);
        }
    }

    private static boolean ownsClass(SCModContainer m, String className) {
        File src = classSource.get(className);
        return src != null && src.equals(m.source);
    }

    /* the mod a class-level annotation belongs to: its modid element, or the only/first mod of the class's jar */
    static SCModContainer ownerOf(String className, String modid) {
        if (modid != null && !modid.isEmpty()) return byId(modid);
        File src = classSource.get(className);
        for (SCModContainer m : MODS) if (m.source.equals(src)) return m;
        return null;
    }

    private static void injectProxies(SCModContainer m) throws Exception {
        for (ASMDataTable.ASMData d : asmData.getAll("net.minecraftforge.fml.common.SidedProxy")) {
            String modId = (String) d.getAnnotationInfo().get("modId");
            if (modId != null && !modId.isEmpty() ? !modId.equals(m.modid) : !ownsClass(m, d.getClassName())) continue;
            Class<?> owner = Class.forName(d.getClassName(), true, classLoader);
            Field f = owner.getDeclaredField(d.getObjectName());
            String target = (String) d.getAnnotationInfo().get("clientSide");
            if (target == null || target.isEmpty()) target = d.getClassName() + "$ClientProxy";
            Object proxy;
            try {
                proxy = Class.forName(target, true, classLoader).getDeclaredConstructor().newInstance();
            } catch (ClassNotFoundException e) {
                /* a "common" proxy used directly: fall back to the server side class */
                String server = (String) d.getAnnotationInfo().get("serverSide");
                if (server == null || server.isEmpty()) server = d.getClassName() + "$ServerProxy";
                proxy = Class.forName(server, true, classLoader).getDeclaredConstructor().newInstance();
            }
            if (!Modifier.isStatic(f.getModifiers())) { Host.log(1, "forge: @SidedProxy field " + f + " is not static"); continue; }
            f.setAccessible(true);
            Reflect.setField(f, null, proxy);
        }
    }

    private static void injectInstances(SCModContainer m) throws Exception {
        for (String ann : new String[]{"net.minecraftforge.fml.common.Mod$Instance", "net.minecraftforge.fml.common.Mod$Metadata"}) {
            boolean isInstance = ann.endsWith("Instance");
            for (ASMDataTable.ASMData d : asmData.getAll(ann)) {
                String target = (String) d.getAnnotationInfo().get("value");
                if (target == null || target.isEmpty()) target = (String) d.getAnnotationInfo().get("owner");
                if (target != null && !target.isEmpty() ? !target.equals(m.modid) : !ownsClass(m, d.getClassName())) continue;
                if (target == null || target.isEmpty()) {
                    /* no explicit mod: only the mod class itself (Forge injects the mod's own @Instance fields) */
                    if (!d.getClassName().equals(m.className)) continue;
                }
                Class<?> owner = Class.forName(d.getClassName(), true, classLoader);
                Field f = owner.getDeclaredField(d.getObjectName());
                f.setAccessible(true);
                Object v = isInstance ? m.instance : m.metadata;
                Reflect.setField(f, Modifier.isStatic(f.getModifiers()) ? null : m.instance, v);
            }
        }
    }

    private static void subscribeAutomatic(SCModContainer m) {
        for (ASMDataTable.ASMData d : asmData.getAll("net.minecraftforge.fml.common.Mod$EventBusSubscriber")) {
            String modid = (String) d.getAnnotationInfo().get("modid");
            SCModContainer owner = ownerOf(d.getClassName(), modid);
            if (owner != m) continue;
            Object sides = d.getAnnotationInfo().get("value");
            if (sides instanceof List) {
                boolean client = false;
                for (Object s : (List<?>) sides) if (Compat.enumName(s).equals("CLIENT")) client = true;
                if (!client) {
                    boolean server = false;
                    for (Object s : (List<?>) sides) if (Compat.enumName(s).equals("SERVER")) server = true;
                    if (!server) continue;
                }
            }
            try {
                Class<?> c = Class.forName(d.getClassName(), true, classLoader);
                MinecraftForge.EVENT_BUS.register(c);
            } catch (Throwable t) {
                Host.disableMod(m, "could not register event subscriber " + d.getClassName(), t);
            }
        }
    }

    /* ------------------------------------------------------------------ stages */
    static void preInit() {
        state = LoaderState.PREINITIALIZATION;
        // ForgeModContainer's preInit comes first: ForgeChunkManager's configuration (the full shim has it)
        try { Class.forName("slopcraft.forge.ChunkLoading").getMethod("config").invoke(null); }
        catch (ClassNotFoundException e) { /* the loader-only shim */ }
        catch (Throwable t) { Host.log(1, "forge: ForgeChunkManager's configuration: " + t); }
        Coremods.postForeign(new FMLPreInitializationEvent());
        dispatchStage(FMLPreInitializationEvent.class, () -> new FMLPreInitializationEvent());
        ObjectHolders.apply();
    }

    /** FMLEvent.description: what FML's loading screen calls a stage ("PreInitialization", ...) */
    static String description(Class<?> event) {
        String cn = event.getName();
        return cn.substring(cn.lastIndexOf('.') + 4, cn.length() - 5);
    }

    /** LoadController.propogateStateMessage: the stage's event to every mod, a fresh one each (as the layer has always
     *  made them), under a progress bar of one step per mod named after it */
    private static void dispatchStage(Class<? extends FMLEvent> event, java.util.function.Supplier<FMLEvent> make) {
        ProgressManager.ProgressBar bar = ProgressManager.push(description(event), MODS.size(), true);
        for (SCModContainer m : MODS) {
            bar.step(m.getName());
            m.dispatch(make.get());
        }
        ProgressManager.pop(bar);
    }

    static void registries() {
        Registrar.fireRegistryEvents(false);
        ObjectHolders.apply();
        Loader.instance().setActiveModContainer(null);
        MinecraftForge.EVENT_BUS.post(new net.minecraftforge.client.event.ModelRegistryEvent());
        // the model loader Forge has from here on (the full shim: slopcraft.forge.client.Models.earlyLoader)
        try { Class.forName("slopcraft.forge.client.Models").getMethod("earlyLoader").invoke(null); }
        catch (ClassNotFoundException e) { /* the loader-only shim */ }
        catch (Throwable t) { Host.log(1, "forge: the model loader: " + t); }
    }

    /** Register<IRecipe>, init, IMC and post-init: Loader.initializeMods up to its "Finishing up" */
    static void finish() {
        Registrar.fireRegistryEvents(true);
        ObjectHolders.apply();
        state = LoaderState.INITIALIZATION;
        Host.loadingStep("Initializing mods Phase 2");     // Loader.initializeMods
        Coremods.postForeign(new FMLInitializationEvent());
        dispatchStage(FMLInitializationEvent.class, () -> new FMLInitializationEvent());
        Host.loadingStep("Initializing mods Phase 3");
        dispatchStage(FMLInterModComms.IMCEvent.class, () -> new FMLInterModComms.IMCEvent());
        state = LoaderState.POSTINITIALIZATION;
        Coremods.postForeign(new FMLPostInitializationEvent());
        dispatchStage(FMLPostInitializationEvent.class, () -> new FMLPostInitializationEvent());
        Host.loadingStep("Finishing up");
    }

    /** FMLLoadCompleteEvent and what follows it, once the engine has stitched the atlas and baked the models
     *  (Host.loadingComplete). Under Forge the models are baked before init, so a mod meets them baked at its
     *  load complete - JEI starts there, and builds its ingredient list from them; were it started before the
     *  engine's one bake, the resource reload after the bake would start it a second time ("Restarting JEI"). */
    static void complete() {
        state = LoaderState.AVAILABLE;
        Coremods.postForeign(new FMLLoadCompleteEvent());
        dispatchStage(FMLLoadCompleteEvent.class, () -> new FMLLoadCompleteEvent());
        Registrar.afterInit();
        Host.loadingStep("Completing Minecraft initialization");
        int ok = 0;
        for (SCModContainer m : MODS) if (!m.disabled) ok++;
        Host.log(0, "forge: " + ok + " of " + MODS.size() + " mod(s) loaded");
        for (SCModContainer m : MODS)
            if (!m.disabled && m.errors > 0) Host.log(1, "forge:   " + m.modid + ": " + m.errors + " error(s) while loading, the first: " + m.firstError);
    }

    public static void dispatchAll(FMLEvent e) { Coremods.postForeign(e); for (SCModContainer m : MODS) m.dispatch(e); }

    /** the coremods' own containers (IFMLLoadingPlugin.getModContainerClass), which are in FML's mod list too */
    public static List<ModContainer> foreignContainers() {
        List<ModContainer> l = new ArrayList<>();
        for (Object o : Coremods.FOREIGN) if (o instanceof ModContainer) l.add((ModContainer) o);
        return l;
    }
}

/* ModLoader - FML's Loader / ModDiscoverer / LoadController, written from scratch for SlopCraft.
 *
 * discover: every *.jar / *.zip in <gamedir>/mods is scanned without loading classes (ClassScanner); @Mod classes
 *   become mods, mcmod.info supplies metadata, and the other annotations Forge acts on (EventBusSubscriber,
 *   Mod.Instance, Mod.Metadata, SidedProxy, Config, ObjectHolder, CapabilityInject) go into the ASMDataTable.
 * sort: mods are ordered by their "dependencies" (required-after / after / before / required-before), keeping the
 *   discovery order (jar name, then class name) where the rules allow; a mod with a missing required dependency is
 *   not loaded.
 * construct -> preInit -> registries (RegistryEvent.NewRegistry, Register<T> per registry, object holders) ->
 *   ModelRegistryEvent; after the resources are loaded: Register<IRecipe> -> init -> IMC -> postInit -> loadComplete.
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
            if (f.isFile() && (n.endsWith(".jar") || n.endsWith(".zip"))) candidates.add(f);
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
        return MODS.size() + Coremods.FOREIGN.size();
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
        JsonElement authors = o.has("authorList") ? o.get("authorList") : o.get("authors");
        if (authors != null && authors.isJsonArray()) for (JsonElement a : authors.getAsJsonArray()) md.authorList.add(a.getAsString());
        // "modid" or "modid@versionRange" (Mekanism's "forge@[14.23.5.2768,)"), as FML's MetadataCollection reads them
        if (useMeta && o.has("dependencies") && o.get("dependencies").isJsonArray())
            for (JsonElement d : o.getAsJsonArray("dependencies")) m.after.add(idOf(d.getAsString()));
        if (useMeta && o.has("requiredMods") && o.get("requiredMods").isJsonArray())
            for (JsonElement d : o.getAsJsonArray("requiredMods")) m.required.add(idOf(d.getAsString()));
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
        for (ClassScanner.Annotation a : ci.annotations) asmData.addASMData(c, descToName(a.desc), cn, cn, a.values);
        for (ClassScanner.Member f : ci.fields) for (ClassScanner.Annotation a : f.annotations) asmData.addASMData(c, descToName(a.desc), cn, f.name, a.values);
        for (ClassScanner.Member m : ci.methods) for (ClassScanner.Annotation a : m.annotations) asmData.addASMData(c, descToName(a.desc), cn, m.name + m.desc, a.values);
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
        /* missing required dependencies: drop the mod (and whatever requires it) */
        Set<File> dropped = new HashSet<>();
        boolean changed = true;
        while (changed) {
            changed = false;
            for (Iterator<SCModContainer> it = byId.values().iterator(); it.hasNext(); ) {
                SCModContainer m = it.next();
                for (String r : m.required) {
                    if (r.equals("forge") || r.equals("minecraft") || r.equals("FML") || r.equals("Forge") || r.equals("mcp")) continue;
                    boolean foreign = false;
                    for (ModContainer c : foreignContainers()) if (r.equals(c.getModId())) foreign = true;
                    if (!byId.containsKey(r) && !foreign) {
                        Host.log(1, "forge: mod " + m.modid + " requires " + r + ", which is not installed; " + m.modid + " is not loaded");
                        if (m.source != null) dropped.add(m.source);
                        it.remove();
                        changed = true;
                        break;
                    }
                }
            }
        }
        // the annotations of a jar left with no loaded mod are not the game's to find
        for (SCModContainer m : byId.values()) dropped.remove(m.source);
        for (File j : dropped) asmData.sc_removeCandidate(j);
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
        Compat.injectCapabilities(asmData);
        // the coremods' own containers first, as FML lists them before the mods: MixinBooter queues its late mixins
        // (the ones aimed at mods' classes) here, before any mod class is loaded
        Coremods.postForeign(new FMLConstructionEvent(classLoader, asmData, null));
        for (SCModContainer m : MODS) {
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
                injectProxies(m);
                injectInstances(m);
                subscribeAutomatic(m);
                Compat.loadConfig(asmData, m.modid, jarClasses.get(m.source));
            } catch (Throwable t) {
                Throwable c = t instanceof InvocationTargetException ? t.getCause() : t;
                Host.disableMod(m, "could not be constructed", c);
            }
            Loader.instance().setActiveModContainer(null);
        }
        for (SCModContainer m : MODS) m.dispatch(new FMLConstructionEvent());
        ObjectHolders.find(asmData);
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
                for (Object s : (List<?>) sides) if (String.valueOf(s).equals("CLIENT")) client = true;
                if (!client) {
                    boolean server = false;
                    for (Object s : (List<?>) sides) if (String.valueOf(s).equals("SERVER")) server = true;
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
        for (SCModContainer m : MODS) m.dispatch(new FMLPreInitializationEvent());
        ObjectHolders.apply();
    }

    static void registries() {
        Registrar.fireRegistryEvents(false);
        ObjectHolders.apply();
        Loader.instance().setActiveModContainer(null);
        MinecraftForge.EVENT_BUS.post(new net.minecraftforge.client.event.ModelRegistryEvent());
    }

    static void finish() {
        Registrar.fireRegistryEvents(true);
        ObjectHolders.apply();
        state = LoaderState.INITIALIZATION;
        Coremods.postForeign(new FMLInitializationEvent());
        for (SCModContainer m : MODS) m.dispatch(new FMLInitializationEvent());
        for (SCModContainer m : MODS) m.dispatch(new FMLInterModComms.IMCEvent());
        state = LoaderState.POSTINITIALIZATION;
        Coremods.postForeign(new FMLPostInitializationEvent());
        for (SCModContainer m : MODS) m.dispatch(new FMLPostInitializationEvent());
        state = LoaderState.AVAILABLE;
        Coremods.postForeign(new FMLLoadCompleteEvent());
        for (SCModContainer m : MODS) m.dispatch(new FMLLoadCompleteEvent());
        Registrar.afterInit();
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

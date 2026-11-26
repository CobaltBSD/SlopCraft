/* Coremods - FML's CoreModManager and LaunchWrapper's tweak loop, written from scratch for SlopCraft: the jars in
 * mods/ whose manifest names an FMLCorePlugin or a TweakClass.
 *
 * WHEN. As FML does it, before any game class is defined: the C side calls installFor as soon as the JVM is up
 * (src/forge/forge_main.c), before the layer's own classes load - verifying those defines vanilla's, and vanilla's
 * Bootstrap defines every block and item class - so a coremod's transformer sees every class the game defines:
 * Forge's, vanilla's (the real bytecode, and the engine's generated classes), the layer's and every mod's.
 *
 * COREMODS. Each FMLCorePlugin jar is put on the game class loader; its IFMLLoadingPlugin is made, in the order of
 * @SortingIndex, its transformers are registered (and its own access transformer, getAccessTransformerClass), it is
 * given FML's data - "coremodList" is the list of plugin wrappers FML hands out, whose public coreModInstance is
 * the plugin (MixinBooter looks through it for its early mixin loaders) - and its setup hook runs. A plugin's
 * getModContainerClass (a DummyModContainer: a mod with no @Mod class, MixinBooter's) becomes a mod
 * (ModLoader.foreignContainers), which receives FML's lifecycle events on its Guava bus.
 *
 * TWEAKERS. A jar whose manifest names a TweakClass (Mixin's MixinTweaker, which SecurityCraft, JourneyMap and
 * Spartan Weaponry bring) is a cascading tweaker, as FML's CoreModManager makes it: its class goes on
 * Launch.blackboard's "TweakClasses", and LaunchWrapper's loop then runs - every tweaker is made, given the options
 * and injectIntoClassLoader, more may be added meanwhile, and at the end each one's getLaunchArguments, which is
 * where Mixin's environment enters its DEFAULT phase and starts applying mixins. "Tweaks" holds FML's own tweaker
 * first, as under FML (MixinBooter asks it which side this is).
 *
 * A jar is also scanned for @Mod classes when its manifest says FMLCorePluginContainsFMLMod or ForceLoadAsMod, as
 * FML scans it; a jar that is neither a coremod nor a tweaker always is.
 *
 * A jar SkippedJars passes over - one built for a Java newer than 8 - is never a candidate.
 *
 * This needs the game class loader (net.minecraft.launchwrapper.LaunchClassLoader as the JVM's system loader);
 * a shim that is not running under it names the coremods it cannot load and goes on. */
package slopcraft.forge;

import java.io.File;
import java.lang.reflect.Method;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Comparator;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.Callable;
import java.util.jar.Attributes;
import java.util.jar.JarFile;
import java.util.jar.Manifest;

import net.minecraft.launchwrapper.ITweaker;
import net.minecraft.launchwrapper.Launch;
import net.minecraft.launchwrapper.LaunchClassLoader;
import net.minecraftforge.fml.relauncher.IFMLLoadingPlugin;

public final class Coremods {
    private Coremods() {}

    /** a loaded plugin: its name (for the log and the mod list), its jar, the plugin object */
    public static final class Plugin {
        public final String name, className;
        public final File jar;
        public final IFMLLoadingPlugin plugin;
        public final int sortIndex;
        public final boolean containsMod;
        Plugin(String name, String className, File jar, IFMLLoadingPlugin plugin, int sortIndex, boolean containsMod) {
            this.name = name; this.className = className; this.jar = jar; this.plugin = plugin; this.sortIndex = sortIndex; this.containsMod = containsMod;
        }
    }

    /** an element of "coremodList", shaped as FML's CoreModManager.FMLPluginWrapper: mods read coreModInstance */
    public static final class PluginWrapper {
        public final String name;
        public final IFMLLoadingPlugin coreModInstance;
        public final List<String> predepends = new ArrayList<>();
        public final File location;
        public final int sortIndex;
        PluginWrapper(Plugin p) { name = p.name; coreModInstance = p.plugin; location = p.jar; sortIndex = p.sortIndex; }
        @Override public String toString() { return name + " {" + predepends + "}"; }
    }

    public static final List<Plugin> PLUGINS = new ArrayList<>();
    /** the DummyModContainer classes plugins named */
    static final List<String> MOD_CONTAINERS = new ArrayList<>();
    /** the coremod jar each of MOD_CONTAINERS came from: FML's InjectedModContainer gives it as the container's
     *  source (a mod that reads every mod's jar - Patchouli's books, CraftingHelper.findFiles - needs one) */
    static final Map<String, File> CONTAINER_JARS = new HashMap<>();
    /** what the early pass (installFor) found: the jars to scan for @Mod classes; null until it ran */
    private static List<File> earlyModJars;
    private static File earlyModsDir;

    /** The C side's early call, before the layer's own classes load (see the header). */
    public static void installFor(String gameDir) {
        try {
            File game = new File(gameDir).getAbsoluteFile(), mods = new File(game, "mods");
            // what a coremod may already ask for: the game directory, as LaunchWrapper and FML know it
            if (Host.gameDir == null) { Host.gameDir = game; Host.configDir = new File(game, "config"); }
            if (Launch.minecraftHome == null) Launch.minecraftHome = game;
            if (Launch.assetsDir == null) Launch.assetsDir = new File(game, "assets");
            // the launch arguments FML's tweaker leaves on the blackboard (FML's LibraryManager reads --mods from them)
            if (!Launch.blackboard.containsKey("forgeLaunchArgs")) {
                Map<String, String> la = new HashMap<>();
                la.put("--gameDir", game.getPath());
                la.put("--assetsDir", Launch.assetsDir.getPath());
                la.put("--version", "1.12.2");
                Launch.blackboard.put("forgeLaunchArgs", la);
                Launch.blackboard.put("launchArgs", la);
            }
            File[] files = mods.listFiles();
            if (files == null) return;
            Arrays.sort(files, Comparator.comparing(File::getName));
            List<File> candidates = new ArrayList<>();
            for (File f : files) {
                String n = f.getName().toLowerCase(Locale.ROOT);
                if (f.isFile() && (n.endsWith(".jar") || n.endsWith(".zip")) && !SkippedJars.skipped(f)) candidates.add(f);
            }
            candidates = withContainedDeps(candidates, game);
            earlyModsDir = mods;
            // the layer's adaptations of Mixin and of Java 8 reflection to this JVM and class loader (the full shim has it), before any coremod runs
            ClassLoader cl = Coremods.class.getClassLoader();
            if (cl instanceof LaunchClassLoader) {
                try {
                    Object mc = Class.forName("slopcraft.forge.LoaderCompat", true, cl).getDeclaredConstructor().newInstance();
                    ((LaunchClassLoader) cl).sc_registerAlwaysTransformer((net.minecraft.launchwrapper.IClassTransformer) mc);
                    // a coremod's patch of an engine class: made to vanilla's bytes, carried into the shim's
                    Object et = Class.forName("slopcraft.forge.EngineTransforms$Hook", true, cl).getDeclaredConstructor().newInstance();
                    ((LaunchClassLoader) cl).sc_setEngineClasses((LaunchClassLoader.SCEngineClasses) et);
                } catch (ClassNotFoundException e) { /* the loader-only shim */ }
            }
            earlyModJars = load(candidates, game);
        } catch (Throwable t) {
            Host.log(1, "forge: loading the coremods failed: " + t);
            Host.logThrowable(t);
        }
    }

    /** FML's LibraryManager: a jar whose manifest lists ContainedDeps carries other jars inside it (LLibrary its
     *  core coremod, a mod its library), which FML extracts and loads as if they were in mods/. They go to
     *  mods/memory_repo/ (extracted again only when the jar inside changed), and a jar that is already there under
     *  the same name, or with the same Maven-Artifact, is not loaded twice. */
    static List<File> withContainedDeps(List<File> jars, File gameDir) {
        List<File> out = new ArrayList<>(jars);
        Set<String> names = new HashSet<>(), artifacts = new HashSet<>();
        for (File j : jars) {
            names.add(j.getName());
            String art = attr(manifest(j), "Maven-Artifact");
            if (art != null) artifacts.add(artifactKey(art));
        }
        File repo = new File(gameDir, "mods/memory_repo");
        for (int i = 0; i < out.size(); i++) {
            File jar = out.get(i);
            String deps = attr(manifest(jar), "ContainedDeps");
            if (deps == null) continue;
            for (String dep : deps.split("\\s+")) {
                if (dep.isEmpty()) continue;
                String file = dep.substring(dep.lastIndexOf('/') + 1);
                if (names.contains(file)) continue;
                try (JarFile jf = new JarFile(jar)) {
                    java.util.jar.JarEntry e = jf.getJarEntry(dep);
                    if (e == null) e = jf.getJarEntry("META-INF/libraries/" + dep);
                    if (e == null) { Host.log(1, "forge: " + jar.getName() + " lists " + dep + " in ContainedDeps, and has no such entry"); continue; }
                    File target = new File(repo, file);
                    if (!target.isFile() || target.length() != e.getSize()) {
                        repo.mkdirs();
                        try (java.io.InputStream in = jf.getInputStream(e)) {
                            java.nio.file.Files.copy(in, target.toPath(), java.nio.file.StandardCopyOption.REPLACE_EXISTING);
                        }
                    }
                    String art = attr(manifest(target), "Maven-Artifact");
                    if (art != null && !artifacts.add(artifactKey(art))) continue;
                    if (SkippedJars.skipped(target)) continue;      // built for a newer Java: refused, and said so
                    names.add(file);
                    out.add(target);
                    Host.log(0, "forge: " + file + " from " + jar.getName() + " (ContainedDeps)");
                } catch (Exception ex) {
                    Host.log(1, "forge: extracting " + dep + " from " + jar.getName() + ": " + ex);
                }
            }
        }
        return out;
    }

    /** group:name of a Maven-Artifact (the version left out: one of a library is enough) */
    private static String artifactKey(String art) {
        String[] p = art.split(":");
        return p.length >= 2 ? p[0] + ":" + p[1] : art;
    }

    /** the jars of mods/ to scan for @Mod classes (ModLoader.discover): the early pass's, or a pass now */
    static List<File> modJars(List<File> candidates, File modsDir) {
        if (earlyModJars != null && earlyModsDir != null && earlyModsDir.equals(modsDir.getAbsoluteFile())) return earlyModJars;
        File game = modsDir.getAbsoluteFile().getParentFile();
        return load(withContainedDeps(candidates, game), game);
    }

    /** The FMLCorePlugin class a jar's manifest names, or null. */
    static String pluginOf(File jar, boolean[] containsMod) {
        Attributes a = manifest(jar);
        if (a == null) return null;
        String p = a.getValue("FMLCorePlugin");
        if (containsMod != null) containsMod[0] = a.getValue("FMLCorePluginContainsFMLMod") != null;
        return p == null || p.trim().isEmpty() ? null : p.trim();
    }

    private static Attributes manifest(File jar) {
        try (JarFile jf = new JarFile(jar)) {
            Manifest m = jf.getManifest();
            return m == null ? null : m.getMainAttributes();
        } catch (Exception e) {
            return null;
        }
    }

    private static String attr(Attributes a, String key) {
        String v = a == null ? null : a.getValue(key);
        return v == null || v.trim().isEmpty() ? null : v.trim();
    }

    /** Loads every coremod and tweaker among the jars; returns the jars that also hold ordinary mods (the rest are
     *  left out of the @Mod scan, as FML leaves them). */
    @SuppressWarnings("unchecked")
    static List<File> load(List<File> jars, File gameDir) {
        List<File> modJars = new ArrayList<>();
        List<Plugin> found = new ArrayList<>();
        ClassLoader cl = Coremods.class.getClassLoader();
        LaunchClassLoader lcl = cl instanceof LaunchClassLoader ? (LaunchClassLoader) cl : null;
        List<Object[]> tweakers = new ArrayList<>();          // {order, class name, jar}
        for (File jar : jars) {
            Attributes a = manifest(jar);
            String cls = attr(a, "FMLCorePlugin"), tweak = attr(a, "TweakClass");
            boolean containsMod = attr(a, "FMLCorePluginContainsFMLMod") != null, force = attr(a, "ForceLoadAsMod") != null;
            if (cls == null && tweak == null) { modJars.add(jar); continue; }
            if (containsMod || force) modJars.add(jar);
            if (lcl == null) {
                Host.log(1, "forge: " + jar.getName() + " is a coremod (" + (cls != null ? cls : tweak)
                            + "); this shim is not running under the game class loader, so it is not loaded");
                continue;
            }
            try { lcl.addURL(jar.toURI().toURL()); } catch (Exception e) { Host.log(1, "forge: " + jar.getName() + ": " + e); continue; }
            if (tweak != null) {
                int order = 0;
                try { order = Integer.parseInt(attr(a, "TweakOrder") == null ? "0" : attr(a, "TweakOrder")); } catch (NumberFormatException e) { }
                tweakers.add(new Object[] {order, tweak, jar});
            }
            if (cls == null) continue;
            try {
                Class<?> c = Class.forName(cls, true, lcl);
                IFMLLoadingPlugin.TransformerExclusions ex = c.getAnnotation(IFMLLoadingPlugin.TransformerExclusions.class);
                if (ex != null) for (String s : ex.value()) if (!s.isEmpty()) lcl.addTransformerExclusion(s);
                IFMLLoadingPlugin.Name nm = c.getAnnotation(IFMLLoadingPlugin.Name.class);
                IFMLLoadingPlugin.SortingIndex si = c.getAnnotation(IFMLLoadingPlugin.SortingIndex.class);
                fmlTweakerFirst(lcl);
                IFMLLoadingPlugin p = (IFMLLoadingPlugin) c.getDeclaredConstructor().newInstance();
                String name = nm != null && !nm.value().isEmpty() ? nm.value() : c.getSimpleName();
                found.add(new Plugin(name, cls, jar, p, si != null ? si.value() : 0, containsMod));
            } catch (Throwable t) {
                Throwable c = t instanceof java.lang.reflect.InvocationTargetException && t.getCause() != null ? t.getCause() : t;
                Host.log(2, "forge: coremod " + cls + " in " + jar.getName() + " failed to load: " + c);
                Host.logThrowable(c);
            }
        }
        found.sort(Comparator.comparingInt(p -> p.sortIndex));
        List<PluginWrapper> wrappers = new ArrayList<>();
        for (Plugin p : found) wrappers.add(new PluginWrapper(p));
        List<String> accessTransformers = new ArrayList<>();
        for (Plugin p : found) {
            Map<String, Object> data = new HashMap<>();
            data.put("mcLocation", gameDir);
            data.put("coremodList", wrappers);
            data.put("runtimeDeobfuscationEnabled", Boolean.TRUE);
            data.put("coremodLocation", p.jar);
            try {
                String[] transformers = p.plugin.getASMTransformerClass();
                int first = lcl.sc_transformerCount();
                if (transformers != null) for (String t : transformers) if (t != null && !t.isEmpty()) lcl.registerTransformer(t);
                // FML's DeobfuscationTransformer sorts at 1000: the coremods before it see vanilla's obfuscated names
                if (p.sortIndex <= 1000) lcl.sc_preDeobfFrom(first);
                // the plugin's own access transformer (a subclass of Forge's AccessTransformer over its rules file),
                // which FML queues with its own and registers after the deobfuscation (FMLDeobfTweaker): SRG names
                String at = p.plugin.getAccessTransformerClass();
                if (at != null && !at.isEmpty()) accessTransformers.add(at);
                String container = p.plugin.getModContainerClass();
                if (container != null && !container.isEmpty()) { MOD_CONTAINERS.add(container); CONTAINER_JARS.put(container, p.jar); }
                p.plugin.injectData(data);
                String setup = p.plugin.getSetupClass();
                if (setup != null && !setup.isEmpty()) {
                    Object hook = Class.forName(setup, true, lcl).getDeclaredConstructor().newInstance();
                    Method inject = hook.getClass().getMethod("injectData", Map.class);
                    inject.invoke(hook, data);
                    ((Callable<?>) hook).call();
                }
                PLUGINS.add(p);
                Host.log(0, "forge: coremod " + p.name + " (" + p.jar.getName() + "): "
                            + (transformers == null ? 0 : transformers.length) + " transformer(s)");
            } catch (Throwable t) {
                Throwable c = t instanceof java.lang.reflect.InvocationTargetException && t.getCause() != null ? t.getCause() : t;
                Host.log(2, "forge: coremod " + p.name + " failed to start: " + c);
                Host.logThrowable(c);
            }
        }
        if (lcl != null) {
            for (String at : accessTransformers) lcl.registerTransformer(at);
            tweakers.sort(Comparator.comparingInt(o -> (Integer) o[0]));
            List<String> names = (List<String>) Launch.blackboard.get("TweakClasses");
            if (names != null) for (Object[] t : tweakers) {
                Host.log(0, "forge: tweaker " + t[1] + " from " + ((File) t[2]).getName());
                if (!names.contains((String) t[1])) names.add((String) t[1]);
            }
            runTweakers(lcl, gameDir);
        }
        return modJars;
    }

    /** Launch.blackboard's "Tweaks", FML's own tweaker first, as it is while FML loads the coremods (an instance made
     *  without its constructor: it is only ever asked its class) */
    @SuppressWarnings("unchecked")
    private static void fmlTweakerFirst(LaunchClassLoader lcl) {
        List<Object> tweaks = (List<Object>) Launch.blackboard.get("Tweaks");
        if (tweaks == null || !tweaks.isEmpty()) return;
        try { tweaks.add(Reflect.allocate(Class.forName("net.minecraftforge.fml.common.launcher.FMLTweaker", false, lcl))); }
        catch (Throwable t) { /* the loader-only shim has no FML tweaker */ }
    }

    private static final Set<String> TWEAKERS_SEEN = new HashSet<>();

    /** LaunchWrapper's Launch.launch loop, over what is on "TweakClasses" now */
    @SuppressWarnings("unchecked")
    static void runTweakers(LaunchClassLoader lcl, File gameDir) {
        List<String> names = (List<String>) Launch.blackboard.get("TweakClasses");
        List<Object> tweaks = (List<Object>) Launch.blackboard.get("Tweaks");
        if (names == null || names.isEmpty()) return;
        fmlTweakerFirst(lcl);
        List<ITweaker> all = new ArrayList<>();
        List<String> args = (List<String>) Launch.blackboard.get("ArgumentList");
        File assets = new File(gameDir, "assets");
        int rounds = 0;
        while (!names.isEmpty() && rounds++ < 64) {
            List<String> now = new ArrayList<>(names);
            names.clear();
            List<ITweaker> batch = new ArrayList<>();
            for (String n : now) {
                if (!TWEAKERS_SEEN.add(n)) continue;
                try {
                    int dot = n.lastIndexOf('.');
                    if (dot > 0) lcl.addClassLoaderExclusion(n.substring(0, dot));
                    ITweaker t = (ITweaker) Class.forName(n, true, lcl).getDeclaredConstructor().newInstance();
                    batch.add(t);
                    if (tweaks != null) tweaks.add(t);
                } catch (Throwable t) {
                    Throwable c = t instanceof java.lang.reflect.InvocationTargetException && t.getCause() != null ? t.getCause() : t;
                    Host.log(2, "forge: tweaker " + n + " could not be made: " + c);
                    Host.logThrowable(c);
                }
            }
            for (ITweaker t : batch) {
                try {
                    t.acceptOptions(new ArrayList<>(), gameDir, assets, "SlopCraft");
                    t.injectIntoClassLoader(lcl);
                    all.add(t);
                } catch (Throwable e) {
                    Host.log(2, "forge: tweaker " + t.getClass().getName() + " failed: " + e);
                    Host.logThrowable(e);
                }
            }
        }
        for (ITweaker t : all) {
            try {
                String[] a = t.getLaunchArguments();
                if (a != null && args != null) args.addAll(Arrays.asList(a));
            } catch (Throwable e) {
                Host.log(2, "forge: tweaker " + t.getClass().getName() + " failed at launch: " + e);
                Host.logThrowable(e);
            }
        }
    }

    // ------------------------------------------------------------------ the plugins' own mod containers

    /** the containers the plugins named (getModContainerClass), made once the mods are found */
    static final List<Object> FOREIGN = new ArrayList<>();
    private static Object foreignBus;
    private static Method busPost;

    private static final boolean FULL_SHIM = classExists("slopcraft.forge.Neutral");
    private static boolean classExists(String n) {
        try { Class.forName(n, false, Coremods.class.getClassLoader()); return true; } catch (Throwable t) { return false; }
    }

    static void makeContainers() {
        if (MOD_CONTAINERS.isEmpty()) return;
        try {
            Class<?> bc = Class.forName("com.google.common.eventbus.EventBus");
            foreignBus = bc.getConstructor(String.class).newInstance("coremod containers");
            busPost = bc.getMethod("post", Object.class);
        } catch (Throwable t) { Host.log(1, "forge: no event bus for the coremods' containers: " + t); }
        for (String n : MOD_CONTAINERS) {
            try {
                Object c = Class.forName(n, true, ModLoader.classLoader).getDeclaredConstructor().newInstance();
                if (foreignBus != null) {
                    for (Method m : c.getClass().getMethods()) {
                        if (!m.getName().equals("registerBus") || m.getParameterCount() != 2) continue;
                        m.invoke(c, foreignBus, null);
                        break;
                    }
                }
                // as FML has it: the plugin's container inside an InjectedModContainer, whose source is the jar
                // (Forge's real class, which only the full shim has - so it is reached by name: java/src alone, the
                // loader-only shim, must compile without it, and there the container stays as it is)
                Object listed = c;
                File jar = CONTAINER_JARS.get(n);
                if (jar != null && c instanceof net.minecraftforge.fml.common.ModContainer && FULL_SHIM
                    && ((net.minecraftforge.fml.common.ModContainer) c).getSource() == null)
                    listed = Class.forName("net.minecraftforge.fml.common.InjectedModContainer")
                        .getConstructor(net.minecraftforge.fml.common.ModContainer.class, File.class).newInstance(c, jar);
                FOREIGN.add(listed);
                Host.log(0, "forge: coremod container " + n);
            } catch (Throwable t) {
                Throwable c = t instanceof java.lang.reflect.InvocationTargetException && t.getCause() != null ? t.getCause() : t;
                Host.log(1, "forge: coremod container " + n + " could not be made: " + c);
                Host.logThrowable(c);
            }
        }
    }

    /** an FML lifecycle event to the plugins' containers, which come before the @Mod containers in FML's list */
    static void postForeign(Object event) {
        if (foreignBus == null || busPost == null) return;
        try { busPost.invoke(foreignBus, event); }
        catch (Throwable t) { Host.log(1, "forge: a coremod container failed on " + event.getClass().getSimpleName() + ": " + t); }
    }
}

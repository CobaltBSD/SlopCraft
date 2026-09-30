/* Coremods - FML's CoreModManager, written from scratch for SlopCraft: the jars in mods/ whose manifest names an
 * FMLCorePlugin. Each is put on the game class loader first, before any mod class loads; its IFMLLoadingPlugin is
 * made and given FML's data, its setup hook runs, and its transformers are registered with the loader, in the
 * order of their @SortingIndex (FML's). From then on every class the game defines passes through them - Forge's,
 * the game's (the real vanilla bytecode, and the engine's bridged classes), and every mod's.
 *
 * A coremod jar is also scanned for @Mod classes when its manifest says FMLCorePluginContainsFMLMod, as in FML.
 * A plugin's getModContainerClass (a DummyModContainer, a mod with no @Mod class) becomes a mod too.
 *
 * This needs the game class loader (net.minecraft.launchwrapper.LaunchClassLoader as the JVM's system loader,
 * src/forge/forge_main.c); a shim that is not running under it names the coremods it cannot load and goes on. */
package slopcraft.forge;

import java.io.File;
import java.lang.reflect.Method;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.Callable;
import java.util.jar.Attributes;
import java.util.jar.JarFile;
import java.util.jar.Manifest;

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

    public static final List<Plugin> PLUGINS = new ArrayList<>();
    /** the DummyModContainer classes plugins named */
    static final List<String> MOD_CONTAINERS = new ArrayList<>();

    /** The FMLCorePlugin class a jar's manifest names, or null. */
    static String pluginOf(File jar, boolean[] containsMod) {
        try (JarFile jf = new JarFile(jar)) {
            Manifest m = jf.getManifest();
            if (m == null) return null;
            Attributes a = m.getMainAttributes();
            String p = a.getValue("FMLCorePlugin");
            if (containsMod != null) containsMod[0] = a.getValue("FMLCorePluginContainsFMLMod") != null;
            return p == null || p.trim().isEmpty() ? null : p.trim();
        } catch (Exception e) {
            return null;
        }
    }

    /** Loads every coremod among the jars; returns the jars that also hold ordinary mods (the rest are left out of
     *  the @Mod scan, as FML leaves them). */
    static List<File> load(List<File> jars, File gameDir) {
        List<File> modJars = new ArrayList<>();
        List<Plugin> found = new ArrayList<>();
        ClassLoader cl = Coremods.class.getClassLoader();
        LaunchClassLoader lcl = cl instanceof LaunchClassLoader ? (LaunchClassLoader) cl : null;
        List<String> coremodNames = new ArrayList<>();
        for (File jar : jars) {
            boolean[] containsMod = {false};
            String cls = pluginOf(jar, containsMod);
            if (cls == null) { modJars.add(jar); continue; }
            if (containsMod[0]) modJars.add(jar);
            if (lcl == null) {
                Host.log(1, "forge: " + jar.getName() + " is a coremod (" + cls + "); this shim is not running under the game class loader, so it is not loaded");
                continue;
            }
            try {
                lcl.addURL(jar.toURI().toURL());
                Class<?> c = Class.forName(cls, true, lcl);
                IFMLLoadingPlugin.TransformerExclusions ex = c.getAnnotation(IFMLLoadingPlugin.TransformerExclusions.class);
                if (ex != null) for (String s : ex.value()) if (!s.isEmpty()) lcl.addTransformerExclusion(s);
                IFMLLoadingPlugin.Name nm = c.getAnnotation(IFMLLoadingPlugin.Name.class);
                IFMLLoadingPlugin.SortingIndex si = c.getAnnotation(IFMLLoadingPlugin.SortingIndex.class);
                IFMLLoadingPlugin p = (IFMLLoadingPlugin) c.getDeclaredConstructor().newInstance();
                String name = nm != null && !nm.value().isEmpty() ? nm.value() : c.getSimpleName();
                found.add(new Plugin(name, cls, jar, p, si != null ? si.value() : 0, containsMod[0]));
                coremodNames.add(name);
            } catch (Throwable t) {
                Host.log(2, "forge: coremod " + cls + " in " + jar.getName() + " failed to load: " + t);
                Host.logThrowable(t);
            }
        }
        found.sort(Comparator.comparingInt(p -> p.sortIndex));
        for (Plugin p : found) {
            Map<String, Object> data = new HashMap<>();
            data.put("mcLocation", gameDir);
            data.put("coremodList", coremodNames);
            data.put("runtimeDeobfuscationEnabled", Boolean.TRUE);
            data.put("coremodLocation", p.jar);
            try {
                p.plugin.injectData(data);
                String setup = p.plugin.getSetupClass();
                if (setup != null && !setup.isEmpty()) {
                    Object hook = Class.forName(setup, true, lcl).getDeclaredConstructor().newInstance();
                    Method inject = hook.getClass().getMethod("injectData", Map.class);
                    inject.invoke(hook, data);
                    ((Callable<?>) hook).call();
                }
                String[] transformers = p.plugin.getASMTransformerClass();
                if (transformers != null) for (String t : transformers) if (t != null && !t.isEmpty()) lcl.registerTransformer(t);
                String container = p.plugin.getModContainerClass();
                if (container != null && !container.isEmpty()) MOD_CONTAINERS.add(container);
                PLUGINS.add(p);
                Host.log(0, "forge: coremod " + p.name + " (" + p.jar.getName() + "): "
                            + (transformers == null ? 0 : transformers.length) + " transformer(s)");
            } catch (Throwable t) {
                Host.log(2, "forge: coremod " + p.name + " failed to start: " + t);
                Host.logThrowable(t);
            }
        }
        return modJars;
    }
}

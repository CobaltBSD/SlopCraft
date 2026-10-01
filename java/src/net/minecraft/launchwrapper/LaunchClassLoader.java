/* LegacyLauncher 1.12 API, written from scratch for SlopCraft: the game class loader.
 *
 * The JVM the Forge layer starts is told to use this as its system class loader (-Djava.system.class.loader,
 * src/forge/forge_jvm.c), so it defines every class of the game - the shim, the libraries, and every mod jar the
 * loader adds (addURL) - exactly as LaunchClassLoader does under Forge. That matters in two ways:
 *
 *  - one loader sees everything. Forge's own code finds a mod's classes by name (Class.forName in
 *    CapabilityManager, the @ObjectHolder and @EventBusSubscriber scans, ...), which works only when the mods are
 *    in the loader that defined Forge, not in a child of it.
 *  - it is where coremods act. Every class it defines passes through the registered IClassTransformers first
 *    (registerTransformer, which the coremod loader calls for each IFMLLoadingPlugin's getASMTransformerClass).
 *
 * The JDK's own classes come from the platform class loader (the extension loader on Java 8, the application
 * loader's parent either way); this package (the launcher's API, which this class
 * belongs to) comes from the loader the JVM defined this class with, so there is one copy of it. Anything else is
 * defined here, from the class path, after the transformers. */
package net.minecraft.launchwrapper;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.net.JarURLConnection;
import java.net.MalformedURLException;
import java.net.URL;
import java.net.URLClassLoader;
import java.net.URLConnection;
import java.security.CodeSigner;
import java.security.CodeSource;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.CopyOnWriteArrayList;

public class LaunchClassLoader extends URLClassLoader {
    public static final int BUFFER_SIZE = 1 << 12;
    private static final boolean DEBUG = Boolean.parseBoolean(System.getProperty("legacy.debugClassLoading", "false"));

    static { ClassLoader.registerAsParallelCapable(); }

    private final List<URL> sources;
    private final ClassLoader parent;
    private final List<IClassTransformer> transformers = new CopyOnWriteArrayList<>();
    private final Map<String, Class<?>> cachedClasses = new ConcurrentHashMap<>();
    private final Set<String> invalidClasses = Collections.newSetFromMap(new ConcurrentHashMap<String, Boolean>());
    private final Set<String> classLoaderExceptions = Collections.newSetFromMap(new ConcurrentHashMap<String, Boolean>());
    private final Set<String> transformerExceptions = Collections.newSetFromMap(new ConcurrentHashMap<String, Boolean>());
    /* What really comes from the loader that defined this one: the launcher's own package. Under LaunchWrapper an
     * exclusion means "the parent loads it", and the parent (the JVM's application loader) has the whole class path;
     * here this loader IS the application's, and the jars a coremod or tweaker brings are only on it - so an
     * exclusion a tweaker adds (Mixin excludes its own packages and ASM's) means what it is for: the class is not
     * transformed, and is defined once, here. Delegating it would find nothing, or a second copy of a package half
     * of which is already defined here (ASM's ClassReader beside another loader's Label). */
    private final Set<String> parentFirst = Collections.newSetFromMap(new ConcurrentHashMap<String, Boolean>());
    /* SlopCraft: transformers that also see the classes excluded from transformation - the layer's adaptations of a
     * library to this loader (slopcraft.forge.LoaderCompat), never a mod's */
    private final List<IClassTransformer> alwaysTransformers = new CopyOnWriteArrayList<>();

    public void sc_registerAlwaysTransformer(IClassTransformer t) { if (t != null) alwaysTransformers.add(t); }

    /* SlopCraft: the engine's classes (the full shim's slopcraft.forge.EngineTransforms). A transformer is written
     * against vanilla's bytecode, which an engine class is not: the transformers get vanilla's own bytes of such a
     * class, and what they changed is merged into the shim's. */
    public interface SCEngineClasses {
        byte[] vanilla(String className);
        byte[] merge(String className, byte[] shim, byte[] vanilla, byte[] transformed);
        /** a vanilla class under the client jar's obfuscated names, and back (slopcraft.forge.NotchNames) */
        byte[] toNotch(byte[] deobf);
        byte[] fromNotch(byte[] notch);
    }
    private volatile SCEngineClasses engineClasses;
    public void sc_setEngineClasses(SCEngineClasses e) { engineClasses = e; }

    /* SlopCraft: the transformers that run before FML's DeobfuscationTransformer (a coremod's whose plugin sorts up to
     * 1000, as FMLDeobfTweaker sorts; slopcraft.forge.Coremods marks them): they see a vanilla class under its
     * obfuscated names, as the client jar has it, and every other transformer sees it under the deobfuscated ones.
     * The layer's classes are deobfuscated already, so a vanilla class is renamed back for the first group and
     * forward again after it (NotchNames) - only when one of them changed it. */
    private final Set<IClassTransformer> preDeobf = Collections.synchronizedSet(Collections.newSetFromMap(new java.util.IdentityHashMap<IClassTransformer, Boolean>()));
    public int sc_transformerCount() { return transformers.size(); }
    public void sc_preDeobfFrom(int index) { for (int i = index; i < transformers.size(); i++) preDeobf.add(transformers.get(i)); }

    /* SlopCraft: the name a transformer gets for a vanilla class, as under FML - its obfuscated (Notch) name, the
     * transformed name being the deobfuscated one. Coremods take that difference to mean they run in an obfuscated
     * game, and look members up by their SRG names, which is what this game's classes have; with the two names
     * equal they would take it for a development workspace and look for MCP names. The class files are found by
     * their deobfuscated names, which is how the shim's jar holds them. */
    private volatile Map<String, String> notchNames;
    private String notchName(String transformedName) {
        Map<String, String> m = notchNames;
        if (m == null) {
            m = new java.util.HashMap<>();
            try (InputStream in = getResourceAsStream("slopcraft/forge/notch-classes.txt")) {
                if (in != null) {
                    java.io.BufferedReader r = new java.io.BufferedReader(new java.io.InputStreamReader(in, java.nio.charset.StandardCharsets.UTF_8));
                    for (String l; (l = r.readLine()) != null; ) {
                        int sp = l.indexOf(' ');
                        if (sp > 0) m.put(l.substring(sp + 1).trim().replace('/', '.'), l.substring(0, sp).replace('/', '.'));
                    }
                }
            } catch (IOException e) { /* no map: the names stay equal */ }
            notchNames = m;
        }
        String n = m.get(transformedName);
        return n != null ? n : transformedName;
    }
    private IClassNameTransformer renameTransformer;

    /** the JVM's system class loader: the class path, with the JVM's own application loader as the parent that
     *  defined this class */
    public LaunchClassLoader(ClassLoader appLoader) {
        this(classPath(), appLoader);
    }

    public LaunchClassLoader(URL[] sources) {
        this(sources, LaunchClassLoader.class.getClassLoader());
    }

    private LaunchClassLoader(URL[] sources, ClassLoader appLoader) {
        super(sources, appLoader != null && appLoader.getParent() != null ? appLoader.getParent() : null);
        this.sources = new CopyOnWriteArrayList<>(java.util.Arrays.asList(sources));
        this.parent = appLoader != null ? appLoader : LaunchClassLoader.class.getClassLoader();
        // the JDK's packages come from the platform loader (Java 8: the extension loader), through super's parent-first delegation
        addClassLoaderExclusion("net.minecraft.launchwrapper.");
        parentFirst.add("net.minecraft.launchwrapper.");
        addTransformerExclusion("javax.");
        addTransformerExclusion("argo.");
        addTransformerExclusion("org.objectweb.asm.");
        addTransformerExclusion("com.google.common.");
        addTransformerExclusion("org.bouncycastle.");
        addTransformerExclusion("net.minecraft.launchwrapper.injector.");
        addTransformerExclusion("slopcraft.forge.");
        if (Launch.classLoader == null) Launch.classLoader = this;
    }

    private static URL[] classPath() {
        String cp = System.getProperty("java.class.path", "");
        List<URL> urls = new ArrayList<>();
        for (String p : cp.split(File.pathSeparator)) {
            if (p.isEmpty()) continue;
            try { urls.add(new File(p).getAbsoluteFile().toURI().toURL()); }
            catch (MalformedURLException e) { /* not a path */ }
        }
        return urls.toArray(new URL[0]);
    }

    public void registerTransformer(String transformerClassName) {
        try {
            IClassTransformer t = (IClassTransformer) loadClass(transformerClassName).getDeclaredConstructor().newInstance();
            transformers.add(t);
            if (t instanceof IClassNameTransformer && renameTransformer == null) renameTransformer = (IClassNameTransformer) t;
        } catch (Exception e) {
            System.err.println("LaunchClassLoader: could not register transformer " + transformerClassName + ": " + e);
        }
    }

    @Override
    protected Class<?> loadClass(String name, boolean resolve) throws ClassNotFoundException {
        // the launcher's own package is the loader's that defined this class
        for (String ex : parentFirst) if (name.startsWith(ex)) return parent.loadClass(name);
        return super.loadClass(name, resolve);
    }

    @Override
    public Class<?> findClass(final String name) throws ClassNotFoundException {
        if (invalidClasses.contains(name)) throw new ClassNotFoundException(name);
        for (String ex : parentFirst) if (name.startsWith(ex)) return parent.loadClass(name);
        Class<?> cached = cachedClasses.get(name);
        if (cached != null) return cached;
        synchronized (getClassLoadingLock(name)) {
            cached = cachedClasses.get(name);
            if (cached != null) return cached;
            boolean excluded = false;
            for (String ex : transformerExceptions) if (name.startsWith(ex)) { excluded = true; break; }
            if (!excluded) for (String ex : classLoaderExceptions) if (name.startsWith(ex)) { excluded = true; break; }
            if (excluded) {
                Class<?> c = defineFromSources(name, name, false);
                cachedClasses.put(name, c);
                return c;
            }
            String transformedName = transformName(name);
            Class<?> c = cachedClasses.get(transformedName);
            if (c != null) return c;
            c = defineFromSources(untransformName(name), transformedName, true);
            cachedClasses.put(transformedName, c);
            return c;
        }
    }

    private Class<?> defineFromSources(String untransformedName, String transformedName, boolean transform) throws ClassNotFoundException {
        try {
            String path = untransformedName.replace('.', '/') + ".class";
            URL url = findResource(path);
            byte[] basic = url == null ? null : readFully(url);
            byte[] bytes = basic;
            if (transform) {
                String name = untransformedName.equals(transformedName) ? notchName(transformedName) : untransformedName;
                SCEngineClasses ec = engineClasses;
                byte[] vanilla = ec != null && !transformers.isEmpty() && basic != null ? ec.vanilla(transformedName) : null;
                if (vanilla != null) bytes = ec.merge(transformedName, basic, vanilla, runTransformers(name, transformedName, vanilla, ec));
                else bytes = runTransformers(name, transformedName, basic, ec);
            }
            for (IClassTransformer t : alwaysTransformers) {
                try { bytes = t.transform(untransformedName, transformedName, bytes); }
                catch (Throwable e) { System.err.println("LaunchClassLoader: " + t.getClass().getName() + " failed on " + transformedName + ": " + e); }
            }
            if (bytes == null) {
                invalidClasses.add(transformedName);
                throw new ClassNotFoundException(transformedName);
            }
            int dot = transformedName.lastIndexOf('.');
            if (dot > 0) {
                String pkg = transformedName.substring(0, dot);
                if (getPackage(pkg) == null) {
                    try { definePackage(pkg, null, null, null, null, null, null, null); }
                    catch (IllegalArgumentException alreadyDefined) { /* another thread did */ }
                }
            }
            CodeSource cs = url == null ? null : new CodeSource(sourceOf(url), (CodeSigner[]) null);
            if (DEBUG) System.err.println("LaunchClassLoader: " + transformedName);
            return defineClass(transformedName, bytes, 0, bytes.length, cs);
        } catch (ClassNotFoundException e) {
            throw e;
        } catch (Throwable t) {
            // a class that cannot be defined is not looked for again - unless what failed was the JVM itself (a
            // stack overflow from a deep chain of class loads), which says nothing about the class
            if (!(t instanceof VirtualMachineError)) invalidClasses.add(transformedName);
            throw new ClassNotFoundException(transformedName, t);
        }
    }

    private static URL sourceOf(URL url) throws IOException {
        URLConnection c = url.openConnection();
        if (c instanceof JarURLConnection) return ((JarURLConnection) c).getJarFileURL();
        return url;
    }

    private static byte[] readFully(URL url) throws IOException {
        URLConnection c = url.openConnection();
        c.setUseCaches(false);
        try (InputStream in = c.getInputStream()) {
            ByteArrayOutputStream out = new ByteArrayOutputStream(BUFFER_SIZE);
            byte[] buf = new byte[BUFFER_SIZE];
            for (int n; (n = in.read(buf)) > 0; ) out.write(buf, 0, n);
            return out.toByteArray();
        }
    }

    private String untransformName(String name) { return renameTransformer != null ? renameTransformer.unmapClassName(name) : name; }
    private String transformName(String name) { return renameTransformer != null ? renameTransformer.remapClassName(name) : name; }

    /* A transformer that throws leaves the class as it was before it: under FML that is a crash, here the class is
     * defined without that one transformer's change. A coremod's patch is written against vanilla's bytecode, and
     * the class it looks for its hook in may be one of the engine's (generated) classes, where the code it wants to
     * patch is not there: failing the definition would take the class away from everyone, the game included. */
    private final Set<String> transformerFailures = Collections.newSetFromMap(new ConcurrentHashMap<String, Boolean>());

    private byte[] runTransformers(String name, String transformedName, byte[] basicClass, SCEngineClasses ec) {
        List<IClassTransformer> all = transformers;
        if (preDeobf.isEmpty() || ec == null || basicClass == null || name.equals(transformedName)) return runTransformers(name, transformedName, basicClass, all);
        List<IClassTransformer> before = new ArrayList<>(), after = new ArrayList<>();
        for (IClassTransformer t : all) (preDeobf.contains(t) ? before : after).add(t);
        // a vanilla class (it has an obfuscated name), with transformers that sort before FML's deobfuscation
        byte[] notch;
        try { notch = ec.toNotch(basicClass); }
        catch (Throwable e) {
            System.err.println("LaunchClassLoader: " + transformedName + " could not be given its obfuscated names (" + e + ")");
            return runTransformers(name, transformedName, basicClass, all);
        }
        byte[] changed = runTransformers(name, transformedName, notch, before);
        byte[] bytes = basicClass;
        if (changed != notch && changed != null) {
            try { bytes = ec.fromNotch(changed); }
            catch (Throwable e) {
                System.err.println("LaunchClassLoader: " + transformedName + " as the coremods changed it could not be deobfuscated again (" + e
                                   + "); the class is defined without their change");
            }
        } else if (changed == null) bytes = null;
        return runTransformers(name, transformedName, bytes, after);
    }

    private byte[] runTransformers(String name, String transformedName, byte[] basicClass, List<IClassTransformer> list) {
        for (IClassTransformer t : list) {
            byte[] before = basicClass;
            try {
                basicClass = t.transform(name, transformedName, basicClass);
            } catch (Throwable e) {
                basicClass = before;
                if (transformerFailures.add(t.getClass().getName() + " " + transformedName)) {
                    System.err.println("LaunchClassLoader: transformer " + t.getClass().getName() + " failed on " + transformedName
                                       + " (" + e + "); the class is defined without its change");
                    StackTraceElement[] st = e.getStackTrace();
                    for (int i = 0; i < st.length && i < 4; i++) System.err.println("LaunchClassLoader:   at " + st[i]);
                }
            }
        }
        return basicClass;
    }

    @Override
    public void addURL(URL url) {
        super.addURL(url);
        sources.add(url);
        invalidClasses.clear();   // a class looked for before this jar was here may be in it
    }

    public List<URL> getSources() { return sources; }
    public List<IClassTransformer> getTransformers() { return Collections.unmodifiableList(transformers); }
    public void addClassLoaderExclusion(String toExclude) { classLoaderExceptions.add(toExclude); }
    public void addTransformerExclusion(String toExclude) { transformerExceptions.add(toExclude); }

    public byte[] getClassBytes(String name) throws IOException {
        URL url = findResource(name.replace('.', '/') + ".class");
        return url == null ? null : readFully(url);
    }

    public void clearNegativeEntries(Set<String> entriesToClear) { invalidClasses.removeAll(entriesToClear); }

    /** for the JVM: a system class loader that is asked to find a class for an agent or a native library path */
    @SuppressWarnings("unused")
    private void appendToClassPathForInstrumentation(String path) throws MalformedURLException {
        addURL(new File(path).toURI().toURL());
    }
}

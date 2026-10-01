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
        // the launcher's own package (and whatever a tweaker excludes) is the loader's that defined this class
        for (String ex : classLoaderExceptions) if (name.startsWith(ex)) return parent.loadClass(name);
        return super.loadClass(name, resolve);
    }

    @Override
    public Class<?> findClass(final String name) throws ClassNotFoundException {
        if (invalidClasses.contains(name)) throw new ClassNotFoundException(name);
        for (String ex : classLoaderExceptions) if (name.startsWith(ex)) return parent.loadClass(name);
        Class<?> cached = cachedClasses.get(name);
        if (cached != null) return cached;
        synchronized (getClassLoadingLock(name)) {
            cached = cachedClasses.get(name);
            if (cached != null) return cached;
            for (String ex : transformerExceptions) {
                if (name.startsWith(ex)) {
                    Class<?> c = defineFromSources(name, name, false);
                    cachedClasses.put(name, c);
                    return c;
                }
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
            byte[] bytes = transform ? runTransformers(untransformedName, transformedName, basic) : basic;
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
            invalidClasses.add(transformedName);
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

    private byte[] runTransformers(String name, String transformedName, byte[] basicClass) {
        for (IClassTransformer t : transformers) {
            try {
                basicClass = t.transform(name, transformedName, basicClass);
            } catch (Throwable e) {
                System.err.println("LaunchClassLoader: transformer " + t.getClass().getName() + " failed on " + transformedName + ": " + e);
                throw e;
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

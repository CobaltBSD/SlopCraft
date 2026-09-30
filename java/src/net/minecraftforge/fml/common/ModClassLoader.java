/* Forge 1.12.2 API, written from scratch for SlopCraft: the class loader Loader.getModClassLoader hands out. The
 * mods' classes are loaded by slopcraft.forge.ModLoader's loader over the jars in the mods directory; this one
 * delegates to it, so Class.forName(name, true, Loader.instance().getModClassLoader()) finds a mod's class exactly
 * as it does in Forge, and it reports the mod jars as its sources. */
package net.minecraftforge.fml.common;

import java.io.File;
import java.net.MalformedURLException;
import java.net.URL;
import java.net.URLClassLoader;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Set;

public class ModClassLoader extends URLClassLoader {
    private static final List<String> STANDARD_LIBRARIES = Arrays.asList("jinput.jar", "lwjgl.jar", "lwjgl_util.jar", "rt.jar");
    private final List<File> sources = new ArrayList<>();

    public ModClassLoader(ClassLoader parent) { super(new URL[0], parent); }

    public void addFile(File modFile) throws MalformedURLException {
        addURL(modFile.toURI().toURL());
        sources.add(modFile);
    }

    @Override
    public Class<?> loadClass(String name) throws ClassNotFoundException { return super.loadClass(name); }

    public File[] getParentSources() { return slopcraft.forge.ModLoader.jarFiles().toArray(new File[0]); }
    public List<String> getDefaultLibraries() { return STANDARD_LIBRARIES; }
    public boolean isDefaultLibrary(File file) { return STANDARD_LIBRARIES.contains(file.getName()); }
    public void clearNegativeCacheFor(Set<String> classList) {}
    public boolean containsSource(File source) { return sources.contains(source) || slopcraft.forge.ModLoader.jarFiles().contains(source); }
}

/* Forge 1.12.2 Loader facade over slopcraft.forge.ModLoader, written from scratch for SlopCraft. */
package net.minecraftforge.fml.common;

import java.io.File;
import java.util.*;

public class Loader {
    public static final String MC_VERSION = "1.12.2";
    private static final Loader INSTANCE = new Loader();
    private ModContainer active;

    public static Loader instance() { return INSTANCE; }
    private ModClassLoader modClassLoader;
    public ModClassLoader getModClassLoader() {
        if (modClassLoader == null) modClassLoader = new ModClassLoader(slopcraft.forge.ModLoader.classLoader);
        return modClassLoader;
    }
    public static boolean isModLoaded(String modid) {
        if (slopcraft.forge.ModLoader.byId(modid) != null) return true;
        for (ModContainer c : slopcraft.forge.ModLoader.foreignContainers()) if (modid != null && modid.equals(c.getModId())) return true;
        return false;
    }
    /** the coremods' own containers first, then the mods, as in FML's list; a mod disableRequestedMods switched off
     *  is in it too (FML's mods list keeps it), but not in getActiveModList, and isModLoaded is false for it */
    public List<ModContainer> getModList() {
        List<ModContainer> l = new ArrayList<>(slopcraft.forge.ModLoader.foreignContainers());
        l.addAll(slopcraft.forge.ModLoader.MODS);
        l.addAll(slopcraft.forge.ModLoader.OFF);
        return l;
    }
    public List<ModContainer> getActiveModList() {
        List<ModContainer> l = new ArrayList<>(slopcraft.forge.ModLoader.foreignContainers());
        for (ModContainer m : slopcraft.forge.ModLoader.MODS) if (!((slopcraft.forge.SCModContainer) m).disabled) l.add(m);
        return l;
    }
    public Map<String, ModContainer> getIndexedModList() {
        Map<String, ModContainer> m = new LinkedHashMap<>();
        for (ModContainer c : getModList()) m.put(c.getModId(), c);
        return m;
    }
    /** each mod's container and its @Mod object, as FML's BiMap has them */
    public com.google.common.collect.BiMap<ModContainer, Object> getModObjectList() {
        com.google.common.collect.BiMap<ModContainer, Object> m = com.google.common.collect.HashBiMap.create();
        for (ModContainer c : slopcraft.forge.ModLoader.MODS) if (c.getMod() != null) m.put(c, c.getMod());
        return m;
    }
    public com.google.common.collect.BiMap<Object, ModContainer> getReversedModObjectList() { return getModObjectList().inverse(); }
    public ModContainer activeModContainer() { return active; }
    public void setActiveModContainer(ModContainer c) { active = c; }
    public File getConfigDir() { return slopcraft.forge.Host.configDir(); }
    public boolean hasReachedState(LoaderState state) { return slopcraft.forge.ModLoader.state.ordinal() >= state.ordinal(); }
    public LoaderState getLoaderState() { return slopcraft.forge.ModLoader.state; }
    public String getMCVersionString() { return "Minecraft " + MC_VERSION; }
    public String getMCPVersionString() { return "MCP 9.42"; }
    private MinecraftDummyContainer minecraft;
    /** Forge's container for Minecraft itself (its id, name and version) */
    public MinecraftDummyContainer getMinecraftModContainer() {
        if (minecraft == null) minecraft = new MinecraftDummyContainer("1.12.2");
        return minecraft;
    }
    public boolean isInState(LoaderState state) { return slopcraft.forge.ModLoader.state == state; }
    public static File getModsDir() { return new File(slopcraft.forge.Host.gameDir(), "mods"); }
}

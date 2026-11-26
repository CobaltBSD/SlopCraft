/* Forge 1.12.2 Loader facade over slopcraft.forge.ModLoader, written from scratch for SlopCraft - the full shim's copy
 * of java/src's, with what is written against the real libraries (guava's BiMap: ForgeChunkManager finds a mod's
 * container through getModObjectList). */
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
    /** a mod, or a container FML lists beside the mods: a coremod's (MixinBooter's) */
    public static boolean isModLoaded(String modid) {
        if (slopcraft.forge.ModLoader.byId(modid) != null) return true;
        for (ModContainer c : slopcraft.forge.ModLoader.foreignContainers()) if (modid != null && modid.equals(c.getModId())) return true;
        return false;
    }
    public List<ModContainer> getModList() { return new ArrayList<>(slopcraft.forge.ModLoader.MODS); }
    public List<ModContainer> getActiveModList() {
        List<ModContainer> l = new ArrayList<>();
        for (ModContainer m : slopcraft.forge.ModLoader.MODS) if (!((slopcraft.forge.SCModContainer) m).disabled) l.add(m);
        return l;
    }
    /** FML's: every mod by its id, Minecraft's and Forge's own containers included (a mod names the owner of a vanilla
     *  block by getIndexedModList().get("minecraft").getName(): Underground Biomes' ore tooltips) */
    public Map<String, ModContainer> getIndexedModList() {
        Map<String, ModContainer> m = new LinkedHashMap<>();
        for (String id : new String[] {"minecraft", "mcp", "FML", "forge"}) m.put(id, slopcraft.forge.ModLoader.byId(id));
        for (ModContainer c : slopcraft.forge.ModLoader.foreignContainers()) m.put(c.getModId(), c);
        for (ModContainer c : slopcraft.forge.ModLoader.MODS) m.put(c.getModId(), c);
        return m;
    }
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

    /** every loaded mod's container and its @Mod object, both ways */
    public com.google.common.collect.BiMap<ModContainer, Object> getModObjectList() {
        com.google.common.collect.BiMap<ModContainer, Object> m = com.google.common.collect.HashBiMap.create();
        for (ModContainer c : slopcraft.forge.ModLoader.MODS) if (c.getMod() != null && !m.containsValue(c.getMod())) m.put(c, c.getMod());
        return com.google.common.collect.ImmutableBiMap.copyOf(m);
    }
    public com.google.common.collect.BiMap<Object, ModContainer> getReversedModObjectList() { return getModObjectList().inverse(); }
}

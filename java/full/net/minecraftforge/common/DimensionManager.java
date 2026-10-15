/* Forge's DimensionManager, bridged: a dimension a mod registers becomes one of the engine's mod dimensions
 * (src/mods.h), with the generator, sky, fog and respawn rule its WorldProvider says it has - read once by
 * slopcraft.forge.Registrar - and the engine runs it. The vanilla three are always registered. */
package net.minecraftforge.common;

import net.minecraft.world.DimensionType;

import java.util.HashMap;
import java.util.Map;

public class DimensionManager {
    private static final Map<Integer, DimensionType> DIMENSIONS = new HashMap<>();
    static {
        DIMENSIONS.put(0, DimensionType.OVERWORLD);
        DIMENSIONS.put(-1, DimensionType.NETHER);
        DIMENSIONS.put(1, DimensionType.THE_END);
    }

    /** the Lua mods' dimensions (slopcraft.forge.Registrar), registered before any Forge mod: their ids are taken */
    private static final Map<Integer, String> ENGINE = new HashMap<>();
    public static void sc_reserve(int id, String name) { ENGINE.put(id, name); }

    public static void registerDimension(int id, DimensionType type) {
        if (DIMENSIONS.containsKey(id))
            throw new IllegalArgumentException(String.format("Failed to register dimension for id %d, One is already registered", id));
        if (ENGINE.containsKey(id))
            throw new IllegalArgumentException(String.format("Failed to register dimension for id %d, One is already registered"
                                                             + " (the Lua mod dimension %s)", id, ENGINE.get(id)));
        DIMENSIONS.put(id, type);
        slopcraft.forge.Registrar.dimension(id, type);
    }

    public static void unregisterDimension(int id) { DIMENSIONS.remove(id); }
    public static boolean isDimensionRegistered(int dim) { return DIMENSIONS.containsKey(dim) || ENGINE.containsKey(dim); }

    /** the lowest id from 0 that no dimension has, a Lua mod's included */
    public static int getNextFreeDimId() {
        int next = 0;
        while (isDimensionRegistered(next)) next++;
        return next;
    }

    public static DimensionType getProviderType(int dim) {
        DimensionType t = DIMENSIONS.get(dim);
        if (t == null) throw new IllegalArgumentException(String.format("Could not get provider type for dimension %d, does not exist", dim));
        return t;
    }

    public static Integer[] getStaticDimensionIDs() { return DIMENSIONS.keySet().toArray(new Integer[0]); }
    public static Integer[] getIDs() { return getStaticDimensionIDs(); }
    public static void initDimension(int dim) { slopcraft.forge.Engine.openDim(dim); }
    public static net.minecraft.world.WorldServer getWorld(int id) {
        return DIMENSIONS.containsKey(id) ? (net.minecraft.world.WorldServer) slopcraft.forge.Peers.world(id, false) : null;
    }

    /** the server's loaded worlds (the engine's open dimensions) */
    public static net.minecraft.world.WorldServer[] getWorlds() {
        int[] dims = slopcraft.forge.Engine.serverDims();
        java.util.List<net.minecraft.world.WorldServer> l = new java.util.ArrayList<>();
        for (int i = 0; dims != null && i < dims.length; i++) {
            net.minecraft.world.WorldServer w = getWorld(dims[i]);
            if (w != null) l.add(w);
        }
        return l.toArray(new net.minecraft.world.WorldServer[0]);
    }

    /** a loaded dimension's WorldProvider (vanilla's: null for one not loaded) */
    public static net.minecraft.world.WorldProvider getProvider(int dim) {
        int[] dims = slopcraft.forge.Engine.serverDims();
        for (int i = 0; dims != null && i < dims.length; i++) if (dims[i] == dim) { net.minecraft.world.WorldServer w = getWorld(dim); return w == null ? null : w.provider; }
        return null;
    }

    /** a new WorldProvider of the dimension's type, set to that dimension */
    public static net.minecraft.world.WorldProvider createProviderFor(int dim) {
        try {
            DimensionType type = getProviderType(dim);
            net.minecraft.world.WorldProvider p = type.createDimension();
            p.setDimension(dim);
            return p;
        } catch (Exception e) {
            throw new RuntimeException(String.format("An error occurred trying to create an instance of WorldProvider %d (%s)", dim, e.getMessage()), e);
        }
    }

    /** every registered dimension of that type */
    public static int[] getDimensions(DimensionType type) {
        return DIMENSIONS.entrySet().stream().filter(e -> e.getValue() == type).mapToInt(Map.Entry::getKey).sorted().toArray();
    }

    /* ---- [fgmisc] */
    /** Forge's: the running world's folder (saves/<folder>), null with no server */
    public static java.io.File getCurrentSaveRootDirectory() {
        net.minecraft.server.MinecraftServer srv = slopcraft.forge.Peers.server();
        if (srv == null) return null;
        return new java.io.File(net.minecraftforge.fml.client.FMLClientHandler.instance().getSavesDirectory(), srv.getFolderName());
    }
    /** Forge's: the dimension ids registered for each type */
    public static Map<DimensionType, it.unimi.dsi.fastutil.ints.IntSortedSet> getRegisteredDimensions() {
        Map<DimensionType, it.unimi.dsi.fastutil.ints.IntSortedSet> map = new java.util.IdentityHashMap<>();
        for (Map.Entry<Integer, DimensionType> e : DIMENSIONS.entrySet())
            map.computeIfAbsent(e.getValue(), k -> new it.unimi.dsi.fastutil.ints.IntRBTreeSet()).add(e.getKey().intValue());
        return map;
    }
}

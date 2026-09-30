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
}

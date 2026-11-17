/* DataFixers - Forge's CompoundDataFixer: the one data fixer of the game, and the engine's fixer reaching the mods'
 * part of it (src/datafix.c, src/forge/forge_ext.c).
 *
 * Forge has one fixer: DataFixesManager.createFixer's CompoundDataFixer, vanilla's fixes and walkers on it under
 * "minecraft", made by the Minecraft constructor and handed to the integrated server - FMLCommonHandler,
 * FMLClientHandler, Minecraft and MinecraftServer all answer that same object. A mod gives itself a data version on
 * it (init(modid, version)), registers its fixes on the ModFixs that returns and its walkers on the fixer; Forge then
 * writes ForgeDataVersion {mod: version} beside DataVersion wherever it saves (a chunk, level.dat, a player) and, as
 * such data loads, runs each mod's fixes newer than the version the data was written with (CompoundDataFixer.process).
 *
 * Here the engine reads and writes the saves and runs vanilla's fixer itself, so the mods' part of it crosses: init
 * registers the mod with the engine as well (nInit: datafix_mod_init), which from then on writes the mod's version
 * into ForgeDataVersion and, loading data older than it, calls fix() with the compound of each type that data holds.
 * The engine walks CompoundDataFixer.process's loop itself (datafix.c process): the fixers - vanilla's and every mod's,
 * Lua or Java - in modFixers' HashMap order, and for each one the data is older than, its fixes and then every walker
 * of the type (vanilla's, then the mods'), so the walkers run once per out-of-date fixer as in Forge. A mod's walker registers its type
 * (nWalker: datafix_mod_walker), and the engine calls walk() with every compound of that type; the IDataFixerData a
 * walker is handed carries the engine's fixer into a compound it found (nNested: datafix_process_nested). What a mod
 * calls on the fixer itself - process on its own data, vanilla's TemplateManager reading a structure - is Forge's
 * own code over this same instance, vanilla's fixes included, as in Forge. */
package slopcraft.forge;

import java.lang.reflect.Field;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;

import net.minecraft.nbt.NBTTagCompound;
import net.minecraft.util.datafix.DataFixer;
import net.minecraft.util.datafix.DataFixesManager;
import net.minecraft.util.datafix.FixTypes;
import net.minecraft.util.datafix.IDataWalker;
import net.minecraft.util.datafix.IFixType;
import net.minecraft.util.datafix.IFixableData;
import net.minecraftforge.common.util.CompoundDataFixer;
import net.minecraftforge.common.util.IDataFixerData;
import net.minecraftforge.common.util.ModFixs;

public final class DataFixers {
    private DataFixers() {}

    /** forge_ext.c registered the natives below */
    static volatile boolean wired;
    /** datafix_mod_init: null, or why the engine refused the mod (a Lua mod gave that id a data version first) */
    private static native String nInit(String mod, int version);
    /** datafix_mod_walker: the engine calls walk() with every compound of the type it fixes from now on */
    private static native void nWalker(int type);
    /** datafix_process_nested: the compound as the engine's fixer left it, null when no fixing is under way */
    private static native byte[] nNested(int type, byte[] nbt);
    /** datafix_data_version: the version the data being fixed gives the mod ("minecraft": its DataVersion), -1 none */
    private static native int nDataVersion(String mod);
    /** datafix_fail: a fix or walker threw - the exception leaves CompoundDataFixer.process and the load fails */
    private static native void nFail();

    private static volatile Fixer instance;

    /** FMLCommonHandler.getDataFixer, and through it every other getDataFixer: the one fixer */
    public static synchronized CompoundDataFixer get() {
        if (instance == null) instance = new Fixer();
        return instance;
    }

    /** Forge's CompoundDataFixer, with what createFixer put on its own (vanilla's fixes under "minecraft", vanilla's
     *  walkers) taken over, and init / registerVanillaWalker passed on to the engine */
    static final class Fixer extends CompoundDataFixer {
        private Field modFixers;
        /** the mods' walkers, by FixTypes ordinal (vanilla's are the engine's own) */
        private final List<List<IDataWalker>> modWalkers = new ArrayList<>();

        Fixer() {
            super(new DataFixer(1343));
            // DataFixesManager.createFixer is Forge's: a CompoundDataFixer holding vanilla's fixes and walkers. Its
            // three tables become this one's, so this is the fixer createFixer would have made, with the hooks. Its
            // walkers' classes (the mobs') read Items as they initialise, which before Bootstrap would fail them for good.
            try {
                DataFixer v = net.minecraft.init.Bootstrap.isRegistered() ? DataFixesManager.createFixer() : null;
                if (v == null) Host.log(1, "forge: the data fixer was asked for before vanilla's Bootstrap: vanilla's fixes are not on it");
                if (v instanceof CompoundDataFixer)
                    for (String n : new String[] {"vanilla", "modFixers", "walkers"}) {
                        Field f = CompoundDataFixer.class.getDeclaredField(n);
                        f.setAccessible(true);
                        f.set(this, f.get(v));
                    }
            } catch (Throwable t) {
                Host.log(1, "forge: vanilla's data fixes are not on the mods' data fixer: " + t);
            }
            for (int i = 0; i < FixTypes.values().length; i++) modWalkers.add(new ArrayList<IDataWalker>());
        }

        /** CompoundDataFixer.init, and the engine's datafix_mod_init (not for "minecraft": vanilla's is the engine's) */
        @Override
        public ModFixs init(String modid, int version) {
            ModFixs r = super.init(modid, version);
            if (!"minecraft".equals(modid) && wired) {
                String err = nInit(modid, version);
                if (err != null) Host.log(1, "forge: the engine has no data version for " + modid + ": " + err);
            }
            return r;
        }

        /** DataFixer.registerWalker (both: the FixTypes one calls this), and the engine's datafix_mod_walker */
        @Override
        public void registerVanillaWalker(IFixType type, IDataWalker walker) {
            super.registerVanillaWalker(type, walker);
            if (modWalkers == null || !(type instanceof FixTypes)) return;   // in the constructor, or a mod's own type
            int t = ((FixTypes) type).ordinal();
            synchronized (modWalkers) {
                boolean first = modWalkers.get(t).isEmpty();
                modWalkers.get(t).add(walker);
                if (first && wired) nWalker(t);
            }
        }

        ModFixs fixs(String mod) {
            try {
                if (modFixers == null) {
                    Field f = CompoundDataFixer.class.getDeclaredField("modFixers");
                    f.setAccessible(true);
                    modFixers = f;
                }
                return (ModFixs) ((Map<?, ?>) modFixers.get(this)).get(mod);
            } catch (ReflectiveOperationException | RuntimeException e) {
                Host.log(1, "forge: CompoundDataFixer.modFixers: " + e);
                return null;
            }
        }

        List<IDataWalker> walkers(int type) {
            synchronized (modWalkers) { return new ArrayList<>(modWalkers.get(type)); }
        }
    }

    private static List<IFixableData> fixes(String mod, int type) {
        Fixer f = instance;
        ModFixs m = f != null && type >= 0 && type < FixTypes.values().length ? f.fixs(mod) : null;
        return m == null ? null : m.getFixes(FixTypes.values()[type]);
    }

    /** forge_ext.c: whether the mod has a fix of the type newer than version (ModFixs.getFixes, getFixVersion) */
    public static boolean wants(String mod, int type, int version) {
        List<IFixableData> l = fixes(mod, type);
        if (l != null) for (IFixableData fix : l) if (fix.getFixVersion() > version) return true;
        return false;
    }

    /** forge_ext.c: CompoundDataFixer.process's loop for one mod - its fixes of the type newer than the version the
     *  data gives it, in its ModFixs' order - over the compound; the result, or null for the compound unchanged */
    public static byte[] fix(String mod, int type, int version, byte[] nbt) {
        List<IFixableData> l = fixes(mod, type);
        if (l == null || nbt == null) return null;
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(true);
        try {
            NBTTagCompound c = Tiles.nbt(nbt);
            for (IFixableData fix : new ArrayList<>(l)) if (fix.getFixVersion() > version) c = fix.fixTagCompound(c);
            return c == null ? null : Tiles.bytes(c);
        } catch (Throwable t) {
            // CompoundDataFixer.process catches nothing: the exception reaches the loader, whose catch drops the data
            // (SaveHandler.readPlayerData, SaveFormatOld.getWorldData; a chunk: see 19-forge.tex)
            Host.log(1, "forge: a data fix of " + mod + " threw; the data is not loaded: " + t);
            Host.logThrowable(t);
            if (wired) nFail();
            return null;
        } finally {
            Host.setLogicalServer(saved);
        }
    }

    /** forge_ext.c: the mods' walkers of the type over the compound, in the order they were registered; the result,
     *  or null for the compound unchanged */
    public static byte[] walk(int type, byte[] nbt) {
        Fixer f = instance;
        if (f == null || nbt == null || type < 0 || type >= FixTypes.values().length) return null;
        List<IDataWalker> ws = f.walkers(type);
        if (ws.isEmpty()) return null;
        // CompoundDataFixer.process's holder: process carries the engine's fixer into a nested compound (the data's
        // own versions hold there, whatever version a walker passes), getVersion answers the version the data was
        // written with (getVersions over its ForgeDataVersion), as Forge's holder does
        IDataFixerData holder = new IDataFixerData() {
            @Override
            public NBTTagCompound process(IFixType t, NBTTagCompound n, int version) {
                if (!(t instanceof FixTypes) || n == null || !wired) return n;
                byte[] r = nNested(((FixTypes) t).ordinal(), Tiles.bytes(n));
                return r == null ? n : Tiles.nbt(r);
            }
            @Override
            public int getVersion(String mod) {
                return wired && mod != null ? nDataVersion(mod) : -1;
            }
        };
        int mcversion = wired ? nDataVersion("minecraft") : -1;
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(true);
        try {
            NBTTagCompound c = Tiles.nbt(nbt);
            for (IDataWalker w : ws) c = w.process(holder, c, mcversion);
            return c == null ? null : Tiles.bytes(c);
        } catch (Throwable t) {
            Host.log(1, "forge: a mod's data walker threw; the data is not loaded: " + t);
            Host.logThrowable(t);
            if (wired) nFail();
            return null;
        } finally {
            Host.setLogicalServer(saved);
        }
    }
}

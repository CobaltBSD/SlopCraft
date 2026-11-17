/* TerrainEvents - Forge's terrain events, posted where Forge's patches to vanilla's generators post them.
 *
 * The engine generates the overworld, the Nether and the End itself (src/gen*.c), so the events Forge's patched
 * ChunkGeneratorOverworld, ChunkGeneratorHell, ChunkGeneratorEnd, ChunkGeneratorFlat, BiomeDecorator and the Biome
 * subclasses post are posted from there, through forge_ext.c, at the same points and with the same arguments:
 * PopulateChunkEvent.Pre / Post and Populate, DecorateBiomeEvent.Pre / Post and Decorate, OreGenEvent.Pre / Post and
 * GenerateMinable, ChunkGeneratorEvent.ReplaceBiomeBlocks and InitNoiseField, InitMapGenEvent, SaplingGrowTreeEvent
 * and BiomeEvent.GetGrassColor / GetFoliageColor / GetWaterColor. What a handler decides goes back: a DENY result
 * skips the feature as it does under Forge, a replaced noise field or map generator is used, a changed colour is
 * drawn, and whatever a handler draws from the event's Random is drawn from the generator's own (SCRandom carries
 * its state across and back), so a handler that uses it shifts vanilla's generation after it exactly as it does
 * under Forge.
 *
 * An event is made only when some handler listens for it (mask(), which the engine reads before posting): a world
 * without such a mod pays one test per event point. */
package slopcraft.forge;

import java.util.HashMap;
import java.util.Map;
import java.util.Random;

import net.minecraft.block.Block;
import net.minecraft.block.state.IBlockState;
import net.minecraft.init.Blocks;
import net.minecraft.util.math.BlockPos;
import net.minecraft.util.math.ChunkPos;
import net.minecraft.world.World;
import net.minecraft.world.biome.Biome;
import net.minecraft.world.chunk.ChunkPrimer;
import net.minecraft.world.gen.IChunkGenerator;
import net.minecraft.world.gen.MapGenBase;
import net.minecraft.world.gen.feature.WorldGenMinable;
import net.minecraft.world.gen.feature.WorldGenerator;
import net.minecraftforge.common.MinecraftForge;
import net.minecraftforge.event.terraingen.BiomeEvent;
import net.minecraftforge.event.terraingen.ChunkGeneratorEvent;
import net.minecraftforge.event.terraingen.DecorateBiomeEvent;
import net.minecraftforge.event.terraingen.InitMapGenEvent;
import net.minecraftforge.event.terraingen.OreGenEvent;
import net.minecraftforge.event.terraingen.PopulateChunkEvent;
import net.minecraftforge.event.terraingen.SaplingGrowTreeEvent;
import net.minecraftforge.event.terraingen.TerrainGen;
import net.minecraftforge.fml.common.eventhandler.Event;
import net.minecraftforge.fml.common.eventhandler.EventBus;

public final class TerrainEvents {
    private TerrainEvents() {}

    /* src/gen_biome.h GEV_*: which event */
    static final int POP_PRE = 0, POP_POST = 1, POPULATE = 2, DEC_PRE = 3, DEC_POST = 4, DECORATE = 5, ORE_PRE = 6,
        ORE_POST = 7, ORE = 8, REPLACE_BIOME_BLOCKS = 9, INIT_NOISE_FIELD = 10, SAPLING = 11, INIT_MAPGEN = 12,
        GRASS_COLOR = 13, FOLIAGE_COLOR = 14, WATER_COLOR = 15;

    private static int maskGeneration = Integer.MIN_VALUE, mask;

    /** a bit per event (1 << GEV_*) that some handler listens for, on the bus Forge posts it on; and bit 31, forge.cfg's
     *  fixVanillaCascading */
    static synchronized int mask() {
        int g = EventBus.sc_generation;
        if (g == maskGeneration && configRead) return mask;
        EventBus ev = MinecraftForge.EVENT_BUS, tg = MinecraftForge.TERRAIN_GEN_BUS, og = MinecraftForge.ORE_GEN_BUS;
        int m = 0;
        try {
            if (ev.hasListeners(PopulateChunkEvent.Pre.class)) m |= 1 << POP_PRE;
            if (ev.hasListeners(PopulateChunkEvent.Post.class)) m |= 1 << POP_POST;
            if (tg.hasListeners(PopulateChunkEvent.Populate.class)) m |= 1 << POPULATE;
            if (ev.hasListeners(DecorateBiomeEvent.Pre.class)) m |= 1 << DEC_PRE;
            if (ev.hasListeners(DecorateBiomeEvent.Post.class)) m |= 1 << DEC_POST;
            if (tg.hasListeners(DecorateBiomeEvent.Decorate.class)) m |= 1 << DECORATE;
            if (og.hasListeners(OreGenEvent.Pre.class)) m |= 1 << ORE_PRE;
            if (og.hasListeners(OreGenEvent.Post.class)) m |= 1 << ORE_POST;
            if (og.hasListeners(OreGenEvent.GenerateMinable.class)) m |= 1 << ORE;
            if (ev.hasListeners(ChunkGeneratorEvent.ReplaceBiomeBlocks.class)) m |= 1 << REPLACE_BIOME_BLOCKS;
            if (ev.hasListeners(ChunkGeneratorEvent.InitNoiseField.class)) m |= 1 << INIT_NOISE_FIELD;
            if (tg.hasListeners(SaplingGrowTreeEvent.class)) m |= 1 << SAPLING;
            if (tg.hasListeners(InitMapGenEvent.class)) m |= 1 << INIT_MAPGEN;
            if (ev.hasListeners(BiomeEvent.GetGrassColor.class)) m |= 1 << GRASS_COLOR;
            if (ev.hasListeners(BiomeEvent.GetFoliageColor.class)) m |= 1 << FOLIAGE_COLOR;
            if (ev.hasListeners(BiomeEvent.GetWaterColor.class)) m |= 1 << WATER_COLOR;
            // [forgegui] bit 16: WorldEvent.PotentialSpawns for a vanilla world's lists (Worldgen.potentialSpawns)
            if (ev.hasListeners(net.minecraftforge.event.world.WorldEvent.PotentialSpawns.class)) m |= 1 << 16;
        } catch (Throwable t) {
            Host.log(1, "forge: the terrain event listeners: " + t);
        }
        if (fixVanillaCascading()) m |= 1 << 31;
        mask = m;
        maskGeneration = g;
        return m;
    }

    /* ------------------------------------------------------------------ forge.cfg */

    private static boolean configRead, logCascading = true, fixVanillaCascading;

    /** the two worldgen settings of config/forge.cfg ("general" category), read as Forge reads them, with Forge's
     *  defaults when the file or the setting is not there; the file is not written */
    private static synchronized void readConfig() {
        if (configRead || Host.configDir == null) return;      // (asked again once the game directory is known)
        configRead = true;
        try {
            java.io.File f = new java.io.File(Host.configDir, "forge.cfg");
            if (!f.isFile()) return;
            net.minecraftforge.common.config.Configuration c = new net.minecraftforge.common.config.Configuration(f);
            logCascading = c.get(net.minecraftforge.common.config.Configuration.CATEGORY_GENERAL, "logCascadingWorldGeneration", true).getBoolean();
            fixVanillaCascading = c.get(net.minecraftforge.common.config.Configuration.CATEGORY_GENERAL, "fixVanillaCascading", false).getBoolean();
        } catch (Throwable t) {
            Host.log(1, "forge: reading forge.cfg: " + t);
        }
        try {
            net.minecraftforge.common.ForgeModContainer.logCascadingWorldGeneration = logCascading;
            net.minecraftforge.common.ForgeModContainer.fixVanillaCascading = fixVanillaCascading;
        } catch (Throwable ignored) { /* a shim without the fields */ }
    }

    static boolean logCascading() { readConfig(); return logCascading; }

    /** forge.cfg fixVanillaCascading: the engine's generators move the two vanilla features Forge moves by 8 */
    static boolean fixVanillaCascading() { readConfig(); return fixVanillaCascading; }

    /* ------------------------------------------------------------------ the Random a handler is given */

    /** java.util.Random over the engine's JRandom state {seed (the 48 bits Random keeps), the cached gaussian's
     *  bits, whether one is cached}: every draw a handler makes is one the generator's Random makes */
    static final class SCRandom extends Random {
        private static final long MULT = 0x5DEECE66DL, MASK = (1L << 48) - 1;
        long s;
        double g;
        boolean hg;

        SCRandom(long[] state) {
            super(0L);
            s = state[0] & MASK;
            g = Double.longBitsToDouble(state[1]);
            hg = state[2] != 0;
        }

        void store(long[] state) {
            state[0] = s;
            state[1] = Double.doubleToRawLongBits(g);
            state[2] = hg ? 1 : 0;
        }

        @Override public synchronized void setSeed(long seed) { s = (seed ^ MULT) & MASK; hg = false; }
        @Override protected int next(int bits) {
            s = (s * MULT + 0xBL) & MASK;
            return (int) (s >>> (48 - bits));
        }
        @Override public synchronized double nextGaussian() {
            if (hg) { hg = false; return g; }
            double v1, v2, q;
            do {
                v1 = 2 * nextDouble() - 1;
                v2 = 2 * nextDouble() - 1;
                q = v1 * v1 + v2 * v2;
            } while (q >= 1 || q == 0);
            double mul = StrictMath.sqrt(-2 * StrictMath.log(q) / q);
            g = v2 * mul;
            hg = true;
            return v1 * mul;
        }
    }

    /* ------------------------------------------------------------------ the events */

    private static final java.util.Set<Integer> failed = new java.util.HashSet<>();

    private static void failedOnce(int ev, Throwable t) {
        if (failed.add(ev)) {
            Host.log(1, "forge: posting terrain event " + ev + " failed: " + t);
            Host.logThrowable(t);
        }
    }

    /** One of the events around a feature; 1 when the feature goes ahead, 0 when a handler denied it. type is the
     *  event's EventType ordinal, (x, y, z) its position, flag its hasVillageGenerated or, for Decorate, whether it
     *  has a placement position; a0/a1 an ore's legacy state and its size | predicate << 16. rand is the engine's
     *  Random state, read back after the handlers. */
    static int fire(int ev, int type, int dim, int cx, int cz, int x, int y, int z, int flag, long[] rand, int a0, int a1) {
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(true);
        SCRandom r = new SCRandom(rand);
        try {
            World w = Peers.world(dim, false);
            ChunkPos cp = new ChunkPos(cx, cz);
            switch (ev) {
            case POP_PRE:
                MinecraftForge.EVENT_BUS.post(new PopulateChunkEvent.Pre(Worldgen.generatorOf(w), w, r, cx, cz, flag != 0));
                return 1;
            case POP_POST:
                MinecraftForge.EVENT_BUS.post(new PopulateChunkEvent.Post(Worldgen.generatorOf(w), w, r, cx, cz, flag != 0));
                return 1;
            case POPULATE:
                return TerrainGen.populate(Worldgen.generatorOf(w), w, r, cx, cz, flag != 0, PopulateChunkEvent.Populate.EventType.values()[type]) ? 1 : 0;
            case DEC_PRE:
                MinecraftForge.EVENT_BUS.post(new DecorateBiomeEvent.Pre(w, r, cp));
                return 1;
            case DEC_POST:
                MinecraftForge.EVENT_BUS.post(new DecorateBiomeEvent.Post(w, r, cp));
                return 1;
            case DECORATE:
                return TerrainGen.decorate(w, r, cp, flag != 0 ? new BlockPos(x, y, z) : null, DecorateBiomeEvent.Decorate.EventType.values()[type]) ? 1 : 0;
            case ORE_PRE:
                MinecraftForge.ORE_GEN_BUS.post(new OreGenEvent.Pre(w, r, new BlockPos(x, y, z)));
                return 1;
            case ORE_POST:
                MinecraftForge.ORE_GEN_BUS.post(new OreGenEvent.Post(w, r, new BlockPos(x, y, z)));
                return 1;
            case ORE:
                return TerrainGen.generateOre(w, r, oreGenerator(type, a0, a1), new BlockPos(x, y, z), OreGenEvent.GenerateMinable.EventType.values()[type]) ? 1 : 0;
            case SAPLING:
                return TerrainGen.saplingGrowTree(w, r, new BlockPos(x, y, z)) ? 1 : 0;
            default:
                return 1;
            }
        } catch (Throwable t) {
            failedOnce(ev, t);
            return 1;
        } finally {
            r.store(rand);
            Host.setLogicalServer(saved);
        }
    }

    /** the WorldGenerator vanilla hands GenerateMinable: the decorator's WorldGenMinable of that ore (the Nether's
     *  quartz with its netherrack predicate), and BiomeHills' emerald generator */
    private static WorldGenerator oreGenerator(int type, int legacy, int sizePredicate) {
        if (type == OreGenEvent.GenerateMinable.EventType.EMERALD.ordinal()) {
            try {
                Class<?> c = Class.forName("net.minecraft.world.biome.BiomeHills$EmeraldGenerator");
                java.lang.reflect.Constructor<?> k = c.getDeclaredConstructor();
                k.setAccessible(true);
                return (WorldGenerator) k.newInstance();
            } catch (Throwable t) {
                return null;
            }
        }
        IBlockState s = Block.getStateById(EngineGenerator.fromLegacy(legacy));
        if (s == null) s = Blocks.STONE.getDefaultState();
        int size = sizePredicate & 0xFFFF;
        if ((sizePredicate >>> 16) == 1)
            return new WorldGenMinable(s, size, net.minecraft.block.state.pattern.BlockMatcher.forBlock(Blocks.NETHERRACK));
        return new WorldGenMinable(s, size);
    }

    /** ChunkGeneratorEvent.ReplaceBiomeBlocks, before the surface pass: the primer (legacy ids, ChunkPrimer's order)
     *  goes to the handlers and comes back with what they changed; false when one denied the surface pass */
    static boolean replaceBiomeBlocks(int dim, int cx, int cz, char[] legacy) {
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(true);
        try {
            World w = Peers.world(dim, false);
            // ChunkPrimer's array is Block.BLOCK_STATE_IDS' numbers - id << 4 | meta, the engine's own legacy ids
            ChunkPrimer p = new ChunkPrimer();
            char[] ids = Worldgen.stateIds(p);
            System.arraycopy(legacy, 0, ids, 0, 65536);
            ChunkGeneratorEvent.ReplaceBiomeBlocks e = new ChunkGeneratorEvent.ReplaceBiomeBlocks(Worldgen.generatorOf(w), cx, cz, p, w);
            MinecraftForge.EVENT_BUS.post(e);
            System.arraycopy(ids, 0, legacy, 0, 65536);
            return e.getResult() != Event.Result.DENY;
        } catch (Throwable t) {
            failedOnce(REPLACE_BIOME_BLOCKS, t);
            return true;
        } finally {
            Host.setLogicalServer(saved);
        }
    }

    /** ChunkGeneratorEvent.InitNoiseField, before the Nether's or the End's density field is computed: the field a
     *  handler that denied the computation left (the engine uses it instead), or null */
    static double[] initNoiseField(int dim, double[] field, int x, int y, int z, int sx, int sy, int sz) {
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(true);
        try {
            World w = Peers.world(dim, false);
            ChunkGeneratorEvent.InitNoiseField e = new ChunkGeneratorEvent.InitNoiseField(Worldgen.generatorOf(w), field, x, y, z, sx, sy, sz);
            MinecraftForge.EVENT_BUS.post(e);
            return e.getResult() == Event.Result.DENY ? e.getNoisefield() : null;
        } catch (Throwable t) {
            failedOnce(INIT_NOISE_FIELD, t);
            return null;
        } finally {
            Host.setLogicalServer(saved);
        }
    }

    /* ------------------------------------------------------------------ InitMapGenEvent */

    /* src/gen_biome.h MT_*: InitMapGenEvent.EventType's ordinals */
    static final int CAVE = 0, MINESHAFT = 1, NETHER_BRIDGE = 2, NETHER_CAVE = 3, RAVINE = 4, SCATTERED_FEATURE = 5,
        STRONGHOLD = 6, VILLAGE = 7, OCEAN_MONUMENT = 8, WOODLAND_MANSION = 9, END_CITY = 10;

    /** the map generators a handler put in place of vanilla's, per dimension, by MT_* */
    private static final Map<Integer, MapGenBase[]> MAP_GENS = new HashMap<>();

    /** InitMapGenEvent for each of the map generators the dimension's vanilla generator makes in its constructor (the
     *  engine's generator kind: 0 overworld, 2 Nether, 3 End); the ones a handler replaced, as bits 1 << MT_*. The
     *  engine then leaves those to the mod's object (mapGenCarve, mapGenStructure). */
    static int initMapGens(int dim, int kind) {
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(true);
        int bits = 0;
        try {
            World w = Peers.world(dim, false);
            IChunkGenerator gen = Worldgen.generatorOf(w);
            int[] types = kind == 0 ? new int[] {CAVE, STRONGHOLD, VILLAGE, MINESHAFT, SCATTERED_FEATURE, RAVINE, OCEAN_MONUMENT, WOODLAND_MANSION}
                        : kind == 2 ? new int[] {NETHER_BRIDGE, NETHER_CAVE}
                        : kind == 3 ? new int[] {END_CITY} : new int[0];
            MapGenBase[] gens = new MapGenBase[11];
            for (int t : types) {
                MapGenBase original = originalMapGen(t, gen);
                if (original == null) continue;
                MapGenBase n = TerrainGen.getModdedMapGen(original, InitMapGenEvent.EventType.values()[t]);
                if (n != null && n != original) { gens[t] = n; bits |= 1 << t; }
            }
            if (bits != 0) {
                MAP_GENS.put(dim, gens);
                StringBuilder b = new StringBuilder();
                for (int t : types) if ((bits & (1 << t)) != 0) b.append(' ').append(InitMapGenEvent.EventType.values()[t]).append('=').append(gens[t].getClass().getName());
                Host.log(0, "forge: dimension " + dim + " generates with the mods' map generators:" + b);
            } else {
                MAP_GENS.remove(dim);
            }
        } catch (Throwable t) {
            failedOnce(INIT_MAPGEN, t);
        } finally {
            Host.setLogicalServer(saved);
        }
        return bits;
    }

    private static MapGenBase originalMapGen(int type, IChunkGenerator gen) {
        switch (type) {
        case CAVE: return new net.minecraft.world.gen.MapGenCaves();
        case RAVINE: return new net.minecraft.world.gen.MapGenRavine();
        case NETHER_CAVE: return new net.minecraft.world.gen.MapGenCavesHell();
        case STRONGHOLD: return new net.minecraft.world.gen.structure.MapGenStronghold();
        case VILLAGE: return new net.minecraft.world.gen.structure.MapGenVillage();
        case MINESHAFT: return new net.minecraft.world.gen.structure.MapGenMineshaft();
        case SCATTERED_FEATURE: return new net.minecraft.world.gen.structure.MapGenScatteredFeature();
        case OCEAN_MONUMENT: return new net.minecraft.world.gen.structure.StructureOceanMonument();
        case NETHER_BRIDGE: return new net.minecraft.world.gen.structure.MapGenNetherBridge();
        case WOODLAND_MANSION:
            return gen instanceof net.minecraft.world.gen.ChunkGeneratorOverworld
                   ? new net.minecraft.world.gen.structure.WoodlandMansion((net.minecraft.world.gen.ChunkGeneratorOverworld) gen) : null;
        case END_CITY:
            return gen instanceof net.minecraft.world.gen.ChunkGeneratorEnd
                   ? new net.minecraft.world.gen.structure.MapGenEndCity((net.minecraft.world.gen.ChunkGeneratorEnd) gen) : null;
        default: return null;
        }
    }

    private static MapGenBase mapGen(int dim, int type) {
        MapGenBase[] g = MAP_GENS.get(dim);
        return g == null || type < 0 || type >= g.length ? null : g[type];
    }

    /** a carver a mod put in place of vanilla's (caves, ravines, the Nether's caves): MapGenBase.generate on the
     *  chunk's primer, which comes back carved */
    static void mapGenCarve(int dim, int type, int cx, int cz, char[] legacy) {
        MapGenBase g = mapGen(dim, type);
        if (g == null) return;
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(true);
        try {
            World w = Peers.world(dim, false);
            ChunkPrimer p = new ChunkPrimer();
            char[] ids = Worldgen.stateIds(p);
            System.arraycopy(legacy, 0, ids, 0, 65536);
            g.generate(w, cx, cz, p);
            System.arraycopy(ids, 0, legacy, 0, 65536);
        } catch (Throwable t) {
            failedOnce(INIT_MAPGEN, t);
        } finally {
            Host.setLogicalServer(saved);
        }
    }

    /** a structure a mod put in place of vanilla's: op 0 MapGenStructure.generate (the starts, with the chunk's
     *  terrain), 1 generateStructure (populate; 1 when something was placed), 2 getNearestStructurePos (-> x, y, z;
     *  flag = findUnexplored), 3 isInsideStructure, 4 isPositionInStructure, 5 MapGenScatteredFeature.isSwampHut.
     *  -> {result, x, y, z} */
    static int[] mapGenStructure(int dim, int type, int op, int cx, int cz, int x, int y, int z, int flag, long[] rand) {
        MapGenBase g = mapGen(dim, type);
        int[] out = new int[4];
        if (!(g instanceof net.minecraft.world.gen.structure.MapGenStructure)) return out;
        net.minecraft.world.gen.structure.MapGenStructure s = (net.minecraft.world.gen.structure.MapGenStructure) g;
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(true);
        SCRandom r = rand != null ? new SCRandom(rand) : null;
        try {
            World w = Peers.world(dim, false);
            BlockPos pos = new BlockPos(x, y, z);
            switch (op) {
            case 0: s.generate(w, cx, cz, new ChunkPrimer()); break;
            case 1: out[0] = s.generateStructure(w, r != null ? r : new Random(), new ChunkPos(cx, cz)) ? 1 : 0; break;
            case 2: {
                BlockPos p = s.getNearestStructurePos(w, pos, flag != 0);
                if (p != null) { out[0] = 1; out[1] = p.getX(); out[2] = p.getY(); out[3] = p.getZ(); }
                break;
            }
            case 3: out[0] = s.isInsideStructure(pos) ? 1 : 0; break;
            case 4: out[0] = s.isPositionInStructure(w, pos) ? 1 : 0; break;
            case 5: out[0] = s instanceof net.minecraft.world.gen.structure.MapGenScatteredFeature
                             && ((net.minecraft.world.gen.structure.MapGenScatteredFeature) s).isSwampHut(pos) ? 1 : 0; break;
            default: break;
            }
            if (op == 1) Tiles.flushVanilla();
        } catch (Throwable t) {
            failedOnce(INIT_MAPGEN, t);
        } finally {
            if (r != null) r.store(rand);
            Host.setLogicalServer(saved);
        }
        return out;
    }

    /* ------------------------------------------------------------------ BiomeEvent colours */

    /** Biome.getModdedBiomeGrassColor / getModdedBiomeFoliageColor / getWaterColorMultiplier: the colour the
     *  handlers make of vanilla's for the biome */
    static int biomeColor(int ev, int biome, int original) {
        try {
            Biome b = Biome.getBiome(biome);
            if (b == null) return original;
            BiomeEvent.BiomeColor e = ev == GRASS_COLOR ? new BiomeEvent.GetGrassColor(b, original)
                                    : ev == FOLIAGE_COLOR ? new BiomeEvent.GetFoliageColor(b, original)
                                    : new BiomeEvent.GetWaterColor(b, original);
            MinecraftForge.EVENT_BUS.post(e);
            return e.getNewColor();
        } catch (Throwable t) {
            failedOnce(ev, t);
            return original;
        }
    }
}

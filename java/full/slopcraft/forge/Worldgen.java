/* Worldgen - a Forge mod's own chunk generator, as one of the engine's (src/gen.c GEN_MOD, src/mods_net.c).
 *
 * A dimension whose WorldProvider.createChunkGenerator returns a generator of the mod's own (not one of vanilla's,
 * which the engine has natively) is registered with the engine under "forge:dim<id>", and the engine asks here for
 * each chunk: the generator's generateChunk(x, z) builds a Chunk from a ChunkPrimer, whose blocks and biomes go back
 * to the engine; populate(x, z) then decorates through the World view, as it does under Forge. One generator per
 * dimension, made from the server's World view the first time it is needed, as WorldServer makes one. */
package slopcraft.forge;

import java.lang.reflect.Field;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

import net.minecraft.world.World;
import net.minecraft.world.chunk.Chunk;
import net.minecraft.world.chunk.ChunkPrimer;
import net.minecraft.world.gen.IChunkGenerator;

public final class Worldgen {
    private Worldgen() {}

    static volatile boolean wired;
    static native boolean nRegister(String name);

    private static final Map<Integer, IChunkGenerator> GENERATORS = new HashMap<>();
    private static Field primerData;

    /** a dimension's generator is the mod's own: register it with the engine; the name the dimension will use */
    private static final java.util.Set<String> NAMES = java.util.concurrent.ConcurrentHashMap.newKeySet();

    static String register(int dim) {
        String name = "forge:dim" + dim;
        NAMES.add(name);
        if (wired) nRegister(name);
        return name;
    }

    /** a dimension the mod's own generator makes (its chunks and biomes are the mod's) */
    public static boolean isModDimension(int dim) { return NAMES.contains("forge:dim" + dim); }

    private static synchronized IChunkGenerator generator(int dim) {
        IChunkGenerator g = GENERATORS.get(dim);
        if (g == null) {
            World w = Peers.world(dim, false);
            g = w.provider.createChunkGenerator();
            GENERATORS.put(dim, g);
        }
        return g;
    }

    /** the generators of the dimensions the engine generates, one per server World as WorldServer keeps one */
    private static final Map<World, IChunkGenerator> ENGINE_GENERATORS = new java.util.WeakHashMap<>();

    /** WorldServer.getChunkProvider().chunkGenerator: the generator this dimension is generated with - the mod's own
     *  (the same object generate and populate use, so a mod's structure maps are the ones it generated) or, for a
     *  dimension the engine generates, the engine's (EngineGenerator, behind vanilla's generator class for it) */
    public static IChunkGenerator generatorOf(World w) {
        if (w == null || w.provider == null) return null;
        try {
            if (NAMES.contains("forge:dim" + w.sc_dim)) return generator(w.sc_dim);
            synchronized (ENGINE_GENERATORS) {
                IChunkGenerator g = ENGINE_GENERATORS.get(w);
                if (g == null) {
                    g = w.provider.createChunkGenerator();
                    if (g == null) g = new EngineGenerator(w, EngineGenerator.OVERWORLD);
                    ENGINE_GENERATORS.put(w, g);
                }
                return g;
            }
        } catch (Throwable t) {
            Host.log(1, "forge: the chunk generator of dimension " + w.sc_dim + ": " + t);
            return null;
        }
    }

    /* the engine's generator of a dimension, for EngineGenerator: generateChunk -> {char[] legacy primer, byte[]
     * biomes}; an operation (0 populate, 1 generateStructures, 2 isInsideStructure, 3 isPositionInStructure,
     * 4 isSwampHut, 5 recreateStructures); the nearest structure -> {x, y, z} or null */
    static native Object[] nEngineGenerate(int dim, int x, int z);
    static native int nEngineOp(int dim, int op, int x, int y, int z, String name);
    static native int[] nEngineNearest(int dim, String name, int x, int y, int z, boolean unexplored);

    private static int dimOf(String name) { return Integer.parseInt(name.substring("forge:dim".length())); }

    private static final boolean TRACE = Boolean.getBoolean("slopcraft.forge.traceWorldgen");
    private static long genNanos, popNanos;
    private static int genCount, popCount;

    /** the engine's call: {char[] primer as legacy ids, byte[] biomes}, or null */
    static Object[] generate(String name, int cx, int cz) {
        long t0 = TRACE ? System.nanoTime() : 0L;
        try { return generate0(name, cx, cz); }
        finally {
            if (TRACE) {
                genNanos += System.nanoTime() - t0;
                if (++genCount % 100 == 0) Host.log(0, String.format("forge: worldgen: %d chunks generated, %.1f ms each; %d populated, %.1f ms each",
                                                                      genCount, genNanos / 1e6 / genCount, popCount, popCount == 0 ? 0.0 : popNanos / 1e6 / popCount));
            }
        }
    }

    private static Object[] generate0(String name, int cx, int cz) {
        int dim = dimOf(name);
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(true);
        try {
            Chunk c = generator(dim).generateChunk(cx, cz);
            if (c == null) return null;
            char[] legacy = new char[65536];
            if (c.sc_primer != null && c.sc_primer.getClass() == ChunkPrimer.class) {
                // ChunkPrimer holds Block.BLOCK_STATE_IDS' numbers, which Forge's GameData makes id << 4 | meta: the
                // engine's legacy ids already (not Block.getStateId's id | meta << 12)
                System.arraycopy(stateIds(c.sc_primer), 0, legacy, 0, 65536);
            } else if (c.sc_primer != null || c.sc_hasStorage()) {
                // a primer of the mod's own class (which keeps its states elsewhere), or the sections the generator
                // filled itself: read through getBlockState, in ChunkPrimer's index order (x << 12 | z << 8 | y)
                net.minecraft.block.state.IBlockState air = net.minecraft.init.Blocks.AIR.getDefaultState();
                for (int x = 0; x < 16; x++)
                    for (int z = 0; z < 16; z++)
                        for (int y = 0; y < 256; y++) {
                            net.minecraft.block.state.IBlockState s = c.getBlockState(x, y, z);
                            if (s == null || s == air) continue;
                            int id = net.minecraft.block.Block.getStateId(s);
                            legacy[x << 12 | z << 8 | y] = (char) (((id & 4095) << 4) | ((id >> 12) & 15));
                        }
            } else {
                return null;
            }
            return new Object[] {legacy, c.getBiomeArray()};
        } catch (Throwable t) {
            Host.log(1, "forge: the chunk generator of dimension " + dim + " failed at " + cx + "," + cz + ": " + t);
            Host.logThrowable(t);
            return null;
        } finally {
            Host.setLogicalServer(saved);
        }
    }

    private static boolean generatorsFailed;

    private static Field sortedGenerators;
    private static java.lang.reflect.Method computeSorted;

    private static Field generatorIndex;

    /** a generator's modGenerationWeight (GameRegistry.worldGeneratorIndex, what sortedGeneratorList is sorted by) */
    @SuppressWarnings("unchecked")
    private static int weightOf(net.minecraftforge.fml.common.IWorldGenerator g) throws ReflectiveOperationException {
        if (generatorIndex == null) {
            generatorIndex = net.minecraftforge.fml.common.registry.GameRegistry.class.getDeclaredField("worldGeneratorIndex");
            generatorIndex.setAccessible(true);
        }
        Integer w = ((java.util.Map<net.minecraftforge.fml.common.IWorldGenerator, Integer>) generatorIndex.get(null)).get(g);
        return w == null ? 0 : w;
    }

    /** GameRegistry.sortedGeneratorList, made as generateWorld makes it (by weight, and for equal weights in the order
     *  of the HashSet the generators were registered into) */
    @SuppressWarnings("unchecked")
    private static List<net.minecraftforge.fml.common.IWorldGenerator> sortedGenerators() throws ReflectiveOperationException {
        Class<?> gr = net.minecraftforge.fml.common.registry.GameRegistry.class;
        if (sortedGenerators == null) {
            sortedGenerators = gr.getDeclaredField("sortedGeneratorList");
            sortedGenerators.setAccessible(true);
            computeSorted = gr.getDeclaredMethod("computeSortedGeneratorList");
            computeSorted.setAccessible(true);
        }
        Object l = sortedGenerators.get(null);
        if (l == null) {
            computeSorted.invoke(null);
            l = sortedGenerators.get(null);
        }
        return (List<net.minecraftforge.fml.common.IWorldGenerator>) l;
    }

    /** GameRegistry.generateWorld, as Chunk.populate calls it on a WorldServer: every mod's IWorldGenerator for the
     *  chunk in GameRegistry's order, each given the same Random seeded as Forge seeds it (note Java's precedence:
     *  nextLong() >> 2 + 1 is a shift by three), with the dimension's chunk generator and chunk provider. Forge's own
     *  loop, run here so that each generator runs with its mod as the active container, as FML finds it on the stack
     *  (what a cascade it causes is logged under, and what a registry call inside it is attributed to). Only those of
     *  weight lo .. hi: the engine runs the list in ranges, the Lua mods' generators (their structures) in their
     *  places by weight between them (mods.c mods_generate_world) - the Random is seeded afresh for each generator,
     *  so a split loop is the same loop. */
    static void generators(int dim, int cx, int cz, int lo, int hi) {
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(true);
        net.minecraftforge.fml.common.ModContainer active = net.minecraftforge.fml.common.Loader.instance().activeModContainer();
        try {
            WorldServerView v = view(dim);
            World w = v.world;
            List<net.minecraftforge.fml.common.IWorldGenerator> gens = sortedGenerators();
            if (!gens.isEmpty()) {
                long worldSeed = w.getSeed();
                java.util.Random fmlRandom = new java.util.Random(worldSeed);
                long xSeed = fmlRandom.nextLong() >> 2 + 1L;
                long zSeed = fmlRandom.nextLong() >> 2 + 1L;
                long chunkSeed = (xSeed * cx + zSeed * cz) ^ worldSeed;
                boolean all = lo == Integer.MIN_VALUE && hi == Integer.MAX_VALUE;
                for (net.minecraftforge.fml.common.IWorldGenerator g : gens) {
                    if (!all) {
                        int wt = weightOf(g);
                        if (wt < lo || wt > hi) continue;
                    }
                    fmlRandom.setSeed(chunkSeed);
                    net.minecraftforge.fml.common.ModContainer owner = ModLoader.ownerOf(g.getClass().getName(), null);
                    net.minecraftforge.fml.common.Loader.instance().setActiveModContainer(owner != null ? owner : active);
                    g.generate(fmlRandom, cx, cz, w, v.generator, v.provider);
                }
            }
            Tiles.flushVanilla();
        } catch (Throwable t) {
            if (!generatorsFailed) {
                generatorsFailed = true;
                Host.log(1, "forge: a mod's world generator failed at chunk " + cx + "," + cz + " of dimension " + dim + ": " + t);
                Host.logThrowable(t);
            }
        } finally {
            net.minecraftforge.fml.common.Loader.instance().setActiveModContainer(active);
            Host.setLogicalServer(saved);
        }
    }

    /** a server World with the chunk generator and provider Chunk.populate hands a generator */
    private static final class WorldServerView {
        final World world;
        final IChunkGenerator generator;
        final net.minecraft.world.chunk.IChunkProvider provider;
        WorldServerView(World w) {
            world = w;
            generator = generatorOf(w);
            provider = w instanceof net.minecraft.world.WorldServer ? ((net.minecraft.world.WorldServer) w).getChunkProvider() : null;
        }
    }
    private static final Map<Integer, WorldServerView> VIEWS = new HashMap<>();

    private static synchronized WorldServerView view(int dim) {
        World w = Peers.world(dim, false);
        WorldServerView v = VIEWS.get(dim);
        if (v == null || v.world != w) { v = new WorldServerView(w); VIEWS.put(dim, v); }
        return v;
    }

    /** Forge's Chunk.logCascadingWorldGeneration: a populate began while another was running. Forge names the mod
     *  whose code is on the stack (LoadController.findActiveContainerFromStack) at warn, and says it of vanilla
     *  ("Minecraft") at debug, which is not shown; so is this, unless forge.cfg turned the log off. */
    static void cascade(int dim, int cx, int cz, int pcx, int pcz) {
        try {
            if (!TerrainEvents.logCascading()) return;
            net.minecraftforge.fml.common.ModContainer mc = modOnStack();
            if (mc == null) return;
            World w = Peers.world(dim, false);
            String type;
            try { type = w.provider.getDimensionType().getName(); } catch (Throwable t) { type = "?"; }
            Host.log(1, String.format("%s loaded a new chunk [%d, %d] in dimension %d (%s) while populating chunk [%d, %d], causing cascading worldgen lag.",
                                      mc.getName(), cx, cz, dim, type, pcx, pcz));
            Host.log(1, "Please report this to the mod's issue tracker. This log can be disabled in the Forge config.");
        } catch (Throwable t) {
            Host.log(1, "forge: logging a cascade: " + t);
        }
    }

    /** the innermost class on the stack that belongs to a mod: its container */
    private static net.minecraftforge.fml.common.ModContainer modOnStack() {
        for (StackTraceElement f : new Throwable().getStackTrace()) {
            net.minecraftforge.fml.common.ModContainer m = ModLoader.ownerOf(f.getClassName(), null);
            if (m != null) return m;
        }
        return null;
    }

    static void populate(String name, int cx, int cz) {
        long t0 = TRACE ? System.nanoTime() : 0L;
        try { populate0(name, cx, cz); }
        finally { if (TRACE) { popNanos += System.nanoTime() - t0; popCount++; } }
    }

    private static void populate0(String name, int cx, int cz) {
        int dim = dimOf(name);
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(true);
        try {
            generator(dim).populate(cx, cz);
            Tiles.flushVanilla();
        } catch (Throwable t) {
            Host.log(1, "forge: populating dimension " + dim + " at " + cx + "," + cz + " failed: " + t);
        } finally {
            Host.setLogicalServer(saved);
        }
    }

    private static volatile boolean creaturesFailed;

    /** The engine's WorldEntitySpawner (src/spawner.c) where a mod decides what spawns - a dimension of a mod's own
     *  generator, or a mod's biome. what 0: Forge's WorldServer.getSpawnListEntryForTypeAt / canCreatureTypeSpawnHere
     *  list (the generator's getPossibleCreatures - Twilight Forest's answers for its major features and, below
     *  y 31, a TF biome's underground monsters - then WorldEvent.PotentialSpawns); what 1: performWorldGenSpawning's
     *  (the biome's getSpawnableList and getSpawningChance). -> {String[] registry names, int[] weight, min, max
     *  and the EntitySpawnPlacementRegistry type (1 IN_WATER, 0 else) per entry, float[] {chance}}; null when it
     *  cannot be answered (the engine's own list then). An entry whose class nobody registered is left out: the
     *  engine has no entity to make of it. */
    static Object[] possibleCreatures(int dim, int what, int cat, int x, int y, int z) {
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(true);
        try {
            World w = Peers.world(dim, false);
            if (!(w instanceof net.minecraft.world.WorldServer)) return null;
            net.minecraft.entity.EnumCreatureType[] types = net.minecraft.entity.EnumCreatureType.values();
            if (cat < 0 || cat >= types.length) return null;
            net.minecraft.util.math.BlockPos pos = new net.minecraft.util.math.BlockPos(x, y, z);
            List<net.minecraft.world.biome.Biome.SpawnListEntry> list;
            float chance = 0.1F;
            if (what == 1) {
                net.minecraft.world.biome.Biome b = w.getBiome(pos);
                list = b.getSpawnableList(types[cat]);
                chance = b.getSpawningChance();
            } else {
                list = ((net.minecraft.world.WorldServer) w).sc_potentialSpawns(types[cat], pos);
            }
            int n = list == null ? 0 : list.size();
            java.util.List<String> names = new java.util.ArrayList<>(n);
            int[] data = new int[n * 4];
            for (int i = 0; i < n; i++) {
                net.minecraft.world.biome.Biome.SpawnListEntry e = list.get(i);
                net.minecraft.util.ResourceLocation key = e == null ? null : net.minecraft.entity.EntityList.getKey(e.entityClass);
                if (key == null) continue;
                net.minecraft.entity.EntityLiving.SpawnPlacementType p =
                    net.minecraft.entity.EntitySpawnPlacementRegistry.getPlacementForEntity(e.entityClass);
                int k = names.size() * 4;
                data[k] = e.itemWeight; data[k + 1] = e.minGroupCount; data[k + 2] = e.maxGroupCount;
                data[k + 3] = p == net.minecraft.entity.EntityLiving.SpawnPlacementType.IN_WATER ? 1 : 0;
                names.add(key.toString());
            }
            return new Object[] {names.toArray(new String[0]), data, new float[] {chance}};
        } catch (Throwable t) {
            if (!creaturesFailed) { creaturesFailed = true; Host.log(1, "forge: the spawn list of dimension " + dim + " at " + x + "," + y + "," + z + ": " + t); }
            return null;
        } finally {
            Host.setLogicalServer(saved);
        }
    }

    /* [forgegui] ForgeEventFactory.getPotentialSpawns over the engine's own list of a vanilla world (src/spawner.c:
     * WorldServer.getSpawnListEntryForTypeAt and canCreatureTypeSpawnHere): WorldEvent.PotentialSpawns with the list
     * as SpawnListEntry objects - an entry's object the same each time it is asked for (keyed by name, weight, group
     * and its place), so an identity test of a handler's finds it - and what the handlers left. names / data: each
     * entry's registry name and {weight, min, max, placement, orig}; -> {String[], int[]} the same way, orig kept for
     * the engine's entries and, for one a handler added, a number of its own object (<= -2, as src/spawner.c's
     * in_list tells entries apart); {} when cancelled (nothing spawns); null when it cannot be asked. */
    private static final Map<String, net.minecraft.world.biome.Biome.SpawnListEntry> ENGINE_ENTRIES = new HashMap<>();
    private static final Map<net.minecraft.world.biome.Biome.SpawnListEntry, Integer> ADDED = new java.util.WeakHashMap<>();
    private static int addedCount;
    private static volatile boolean potentialFailed;

    @SuppressWarnings("unchecked")
    static Object[] potentialSpawns(int dim, int cat, int x, int y, int z, String[] names, int[] data) {
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(true);
        try {
            World w = Peers.world(dim, false);
            if (w == null || names == null || data == null || data.length < names.length * 5) return null;
            net.minecraft.entity.EnumCreatureType[] types = net.minecraft.entity.EnumCreatureType.values();
            if (cat < 0 || cat >= types.length) return null;
            List<net.minecraft.world.biome.Biome.SpawnListEntry> list = new java.util.ArrayList<>(names.length);
            java.util.IdentityHashMap<net.minecraft.world.biome.Biome.SpawnListEntry, Integer> origOf = new java.util.IdentityHashMap<>();
            for (int i = 0; i < names.length; i++) {
                int o = i * 5;
                Class<? extends net.minecraft.entity.Entity> k = net.minecraft.entity.EntityList.getClass(new net.minecraft.util.ResourceLocation(names[i]));
                if (k == null || !net.minecraft.entity.EntityLiving.class.isAssignableFrom(k)) continue;
                String key = names[i] + "/" + data[o] + "/" + data[o + 1] + "/" + data[o + 2] + "/" + data[o + 4];
                net.minecraft.world.biome.Biome.SpawnListEntry e = ENGINE_ENTRIES.get(key);
                if (e == null) {
                    if (ENGINE_ENTRIES.size() > 4096) ENGINE_ENTRIES.clear();
                    e = new net.minecraft.world.biome.Biome.SpawnListEntry((Class<? extends net.minecraft.entity.EntityLiving>) k, data[o], data[o + 1], data[o + 2]);
                    ENGINE_ENTRIES.put(key, e);
                }
                origOf.put(e, data[o + 4]);
                list.add(e);
            }
            net.minecraftforge.event.world.WorldEvent.PotentialSpawns ev = new net.minecraftforge.event.world.WorldEvent.PotentialSpawns(
                w, types[cat], new net.minecraft.util.math.BlockPos(x, y, z), list);
            if (net.minecraftforge.common.MinecraftForge.EVENT_BUS.post(ev)) return new Object[0];
            List<net.minecraft.world.biome.Biome.SpawnListEntry> out = ev.getList();
            java.util.List<String> on = new java.util.ArrayList<>(out.size());
            int[] od = new int[out.size() * 5];
            for (net.minecraft.world.biome.Biome.SpawnListEntry e : out) {
                net.minecraft.util.ResourceLocation key = e == null ? null : net.minecraft.entity.EntityList.getKey(e.entityClass);
                if (key == null) continue;
                int k = on.size() * 5;
                Integer orig = origOf.get(e);
                if (orig == null) {
                    synchronized (ADDED) {
                        orig = ADDED.get(e);
                        if (orig == null) { orig = -(1 << 29) - (addedCount++ & ((1 << 28) - 1)); ADDED.put(e, orig); }
                    }
                }
                net.minecraft.entity.EntityLiving.SpawnPlacementType p =
                    net.minecraft.entity.EntitySpawnPlacementRegistry.getPlacementForEntity(e.entityClass);
                od[k] = e.itemWeight; od[k + 1] = e.minGroupCount; od[k + 2] = e.maxGroupCount;
                od[k + 3] = p == net.minecraft.entity.EntityLiving.SpawnPlacementType.IN_WATER ? 1 : 0;
                od[k + 4] = orig;
                on.add(key.toString());
            }
            return new Object[] {on.toArray(new String[0]), java.util.Arrays.copyOf(od, on.size() * 5)};
        } catch (Throwable t) {
            if (!potentialFailed) { potentialFailed = true; Host.log(1, "forge: WorldEvent.PotentialSpawns in dimension " + dim + ": " + t); }
            return null;
        } finally {
            Host.setLogicalServer(saved);
        }
    }

    /** ChunkPrimer's own array of state ids (its only char[]) */
    static char[] stateIds(ChunkPrimer p) throws IllegalAccessException {
        if (primerData == null) {
            for (Field f : ChunkPrimer.class.getDeclaredFields()) {
                if (f.getType() == char[].class && !java.lang.reflect.Modifier.isStatic(f.getModifiers())) { f.setAccessible(true); primerData = f; break; }
            }
        }
        return (char[]) primerData.get(p);
    }
}

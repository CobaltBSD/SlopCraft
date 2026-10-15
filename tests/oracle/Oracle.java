/* Oracle - Mojang's own 1.12.2 world generator, run headless, as the reference the engine's is compared with.
 *
 * What runs is the UNPATCHED vanilla client jar (no Forge patch: Forge changes MapGenCaves and MapGenRavine), remapped
 * to MCP names by Remap.java, with a real WorldServer, ChunkProviderServer, AnvilSaveHandler and MapStorage of its
 * own. Only the MinecraftServer and PlayerList are hollow (allocated without a constructor): WorldServer asks them for
 * view distances and nothing else. tests/oracle/run.sh builds it and drives the comparisons.
 *
 *   Oracle gen      SEED DIM TYPE CHUNKS OUT [FEATURES [OPTIONS]]
 *       ChunkGenerator*.generateChunk for every chunk of CHUNKS ("cx cz" lines, in that order) -> records, stage 9.
 *       ORACLE_STAGES=1 also writes the primer between the stages generateChunk runs: overworld 0 setBlocksInChunk,
 *       1 replaceBiomeBlocks, 2 caves, 3 ravines; Nether 0 prepareHeights, 1 buildSurfaces, 2 caves.
 *   Oracle carve    SEED DIM TYPE cave|ravine|hell IN OUT
 *       the carver alone on the primers of IN (records), one record out per record in.
 *   Oracle starts   SEED DIM TYPE CHUNKS SAVEDIR [FEATURES]
 *       the spawn search (overworld), then generateChunk for every chunk (the structure starts it makes), then
 *       MapStorage.saveAllData: SAVEDIR/data/*.dat.
 *   Oracle pop      SEED DIM TYPE CHUNKS SAVEDIR [FEATURES]
 *       WorldServer.initialize (the spawn search, overworld only), then ChunkProviderServer.provideChunk for every chunk
 *       in order - generation, population and cascades exactly as the server does them - and the save (region files,
 *       level.dat, data/). ORACLE_WATCH="x,y,z;..." prints every setBlockState at those positions with its stack.
 *   Oracle find     SEED DIM TYPE NAME X Z      getNearestStructurePos from (X, Z)
 *   Oracle fixtures SEED                        the vanilla values tests/test_gen.c test_vanilla_fixtures pins
 *
 * A record: int32 cx, int32 cz, int32 stage, 65536 uint16 legacy values (id << 4 | meta) in ChunkPrimer order
 * (x << 12 | z << 8 | y), all little-endian. */
import java.io.*;
import java.lang.reflect.*;
import java.nio.*;
import java.nio.file.*;
import java.util.*;

import net.minecraft.block.Block;
import net.minecraft.block.state.IBlockState;
import net.minecraft.init.Bootstrap;
import net.minecraft.profiler.Profiler;
import net.minecraft.server.MinecraftServer;
import net.minecraft.server.management.PlayerList;
import net.minecraft.util.math.BlockPos;
import net.minecraft.util.datafix.DataFixesManager;
import net.minecraft.world.GameType;
import net.minecraft.world.WorldServer;
import net.minecraft.world.WorldSettings;
import net.minecraft.world.WorldType;
import net.minecraft.world.biome.Biome;
import net.minecraft.world.chunk.Chunk;
import net.minecraft.world.chunk.ChunkPrimer;
import net.minecraft.world.chunk.storage.AnvilSaveHandler;
import net.minecraft.world.gen.ChunkGeneratorHell;
import net.minecraft.world.gen.ChunkGeneratorOverworld;
import net.minecraft.world.gen.ChunkProviderServer;
import net.minecraft.world.gen.IChunkGenerator;
import net.minecraft.world.gen.MapGenBase;
import net.minecraft.world.storage.MapStorage;
import net.minecraft.world.storage.WorldInfo;

public class Oracle {
    static sun.misc.Unsafe U;
    static WorldSettings lastSettings;
    static Field primerData;

    public static class FakeServer extends MinecraftServer {
        public FakeServer() { super(null, null, null, null, null, null, null); }
        public boolean init() { return true; }
        public boolean canStructuresSpawn() { return true; }
        public GameType getGameType() { return GameType.SURVIVAL; }
        public net.minecraft.world.EnumDifficulty getDifficulty() { return net.minecraft.world.EnumDifficulty.NORMAL; }
        public boolean isHardcore() { return false; }
        public int getOpPermissionLevel() { return 4; }
        public boolean shouldBroadcastRconToOps() { return false; }
        public boolean shouldBroadcastConsoleToOps() { return false; }
        public boolean isDedicatedServer() { return true; }
        public boolean shouldUseNativeTransport() { return false; }
        public boolean isCommandBlockEnabled() { return false; }
        public String shareToLAN(GameType t, boolean b) { return null; }
    }
    public static class FakeList extends PlayerList {
        public FakeList() { super(null); }
    }

    /* ORACLE_WATCH: every setBlockState at the watched positions, with the world-generation frames of its stack */
    public static class TraceWorld extends WorldServer {
        static final Set<Long> WATCH = new HashSet<>();
        static {
            for (String p : System.getenv("ORACLE_WATCH").split(";")) {
                String[] c = p.split(",");
                WATCH.add(new BlockPos(Integer.parseInt(c[0].trim()), Integer.parseInt(c[1].trim()), Integer.parseInt(c[2].trim())).toLong());
            }
        }
        public TraceWorld(MinecraftServer s, net.minecraft.world.storage.ISaveHandler h, WorldInfo i, int d, Profiler p) { super(s, h, i, d, p); }
        @Override public boolean setBlockState(BlockPos pos, IBlockState st, int flags) {
            if (WATCH.contains(pos.toLong())) {
                StringBuilder b = new StringBuilder();
                for (StackTraceElement e : new Throwable().getStackTrace()) {
                    String c = e.getClassName();
                    if (c.startsWith("net.minecraft.")) b.append(' ').append(c.substring(c.lastIndexOf('.') + 1)).append('.').append(e.getMethodName());
                }
                int v = Block.BLOCK_STATE_IDS.get(st), o = Block.BLOCK_STATE_IDS.get(getBlockState(pos));
                System.out.println("WATCH " + pos.getX() + " " + pos.getY() + " " + pos.getZ() + " <- " + (v >> 4) + ":" + (v & 15)
                                   + " was " + (o >> 4) + ":" + (o & 15) + " light " + getLight(pos) + b);
            }
            return super.setBlockState(pos, st, flags);
        }
    }

    static Object field(Object o, Class<?> c, String name) throws Exception {
        Field f = c.getDeclaredField(name);
        f.setAccessible(true);
        return f.get(o);
    }
    static void setField(Object o, Class<?> c, String name, Object v) throws Exception {
        Field f = c.getDeclaredField(name);
        f.setAccessible(true);
        f.set(o, v);
    }

    static WorldServer world(long seed, int dim, String type, boolean features, String options, File saveDir) throws Exception {
        MinecraftServer srv = (MinecraftServer) U.allocateInstance(FakeServer.class);
        PlayerList pl = (PlayerList) U.allocateInstance(FakeList.class);
        setField(pl, PlayerList.class, "viewDistance", 10);
        setField(srv, MinecraftServer.class, "playerList", pl);
        WorldType wt = WorldType.byName(type);
        if (wt == null) throw new IllegalArgumentException("world type " + type);
        WorldSettings ws = new WorldSettings(seed, GameType.SURVIVAL, features, false, wt);
        ws.setGeneratorOptions(options);
        lastSettings = ws;
        WorldInfo info = new WorldInfo(ws, "oracle");
        saveDir.mkdirs();
        AnvilSaveHandler sh = new AnvilSaveHandler(saveDir.getParentFile(), saveDir.getName(), true, DataFixesManager.createFixer());
        WorldServer w = System.getenv("ORACLE_WATCH") != null ? new TraceWorld(srv, sh, info, dim, new Profiler())
                                                               : new WorldServer(srv, sh, info, dim, new Profiler());
        setField(w, net.minecraft.world.World.class, "mapStorage", new MapStorage(sh));   /* WorldServer.init's */
        return w;
    }

    static File tmp() throws IOException { return new File(Files.createTempDirectory("oracle").toFile(), "w"); }

    static IChunkGenerator gen(WorldServer w) throws Exception {
        return (IChunkGenerator) field(w.getChunkProvider(), ChunkProviderServer.class, "chunkGenerator");
    }

    static char[] data(ChunkPrimer p) throws Exception {
        if (primerData == null) { primerData = ChunkPrimer.class.getDeclaredField("data"); primerData.setAccessible(true); }
        return (char[]) primerData.get(p);
    }

    static void write(DataOutputStream out, int cx, int cz, int stage, char[] d) throws IOException {
        ByteBuffer b = ByteBuffer.allocate(12 + 131072).order(ByteOrder.LITTLE_ENDIAN);
        b.putInt(cx).putInt(cz).putInt(stage);
        for (int i = 0; i < 65536; i++) b.putChar(d[i]);
        out.write(b.array());
    }

    static char[] fromChunk(Chunk c) {
        char[] d = new char[65536];
        for (int x = 0; x < 16; x++)
            for (int z = 0; z < 16; z++)
                for (int y = 0; y < 256; y++) d[x << 12 | z << 8 | y] = (char) Block.BLOCK_STATE_IDS.get(c.getBlockState(x, y, z));
        return d;
    }

    static List<int[]> chunks(String file) throws IOException {
        List<int[]> l = new ArrayList<>();
        for (String s : Files.readAllLines(Paths.get(file))) {
            s = s.trim();
            if (s.isEmpty() || s.startsWith("#")) continue;
            String[] p = s.split("\\s+");
            l.add(new int[] {Integer.parseInt(p[0]), Integer.parseInt(p[1])});
        }
        return l;
    }

    /* FNV-1a over the block ids (low byte, high byte) of a box, y outermost, then z, then x: test_gen.c's box_hash */
    static int boxHash(net.minecraft.world.World w, int x0, int y0, int z0, int x1, int y1, int z1) {
        int h = 0x811C9DC5;
        for (int y = y0; y <= y1; y++)
            for (int z = z0; z <= z1; z++)
                for (int x = x0; x <= x1; x++) {
                    int v = Block.BLOCK_STATE_IDS.get(w.getBlockState(new BlockPos(x, y, z))) >> 4;
                    h = (h ^ (v & 0xFF)) * 16777619;
                    h = (h ^ ((v >> 8) & 0xFF)) * 16777619;
                }
        return h;
    }

    public static void main(String[] a) throws Exception {
        Field uf = sun.misc.Unsafe.class.getDeclaredField("theUnsafe");
        uf.setAccessible(true);
        U = (sun.misc.Unsafe) uf.get(null);
        Bootstrap.register();
        String mode = a[0];
        long seed = Long.parseLong(a[1]);
        switch (mode) {
        case "gen": {
            int dim = Integer.parseInt(a[2]);
            WorldServer w = world(seed, dim, a[3], a.length <= 6 || !a[6].equals("0"), a.length > 7 ? a[7] : "", tmp());
            IChunkGenerator g = gen(w);
            boolean stages = System.getenv("ORACLE_STAGES") != null;
            try (DataOutputStream out = new DataOutputStream(new BufferedOutputStream(new FileOutputStream(a[5]), 1 << 20))) {
                for (int[] c : chunks(a[4])) {
                    if (stages) stages(w, g, c[0], c[1], out);
                    write(out, c[0], c[1], 9, fromChunk(g.generateChunk(c[0], c[1])));
                }
            }
            break;
        }
        case "carve": {
            WorldServer w = world(seed, Integer.parseInt(a[2]), a[3], true, "", tmp());
            MapGenBase carver = a[4].equals("cave") ? new net.minecraft.world.gen.MapGenCaves()
                              : a[4].equals("ravine") ? new net.minecraft.world.gen.MapGenRavine()
                              : new net.minecraft.world.gen.MapGenCavesHell();
            ByteBuffer in = ByteBuffer.wrap(Files.readAllBytes(Paths.get(a[5]))).order(ByteOrder.LITTLE_ENDIAN);
            try (DataOutputStream out = new DataOutputStream(new BufferedOutputStream(new FileOutputStream(a[6]), 1 << 20))) {
                while (in.remaining() >= 12 + 131072) {
                    int cx = in.getInt(), cz = in.getInt(), st = in.getInt();
                    ChunkPrimer p = new ChunkPrimer();
                    char[] d = data(p);
                    for (int i = 0; i < 65536; i++) d[i] = in.getChar();
                    carver.generate(w, cx, cz, p);
                    write(out, cx, cz, st, d);
                }
            }
            break;
        }
        case "starts": {
            int dim = Integer.parseInt(a[2]);
            WorldServer w = world(seed, dim, a[3], a.length <= 6 || !a[6].equals("0"), "", new File(a[5]));
            IChunkGenerator g = gen(w);
            if (dim == 0) w.initialize(lastSettings);      /* the spawn search, as the engine's world_create runs it */
            for (int[] c : chunks(a[4])) g.generateChunk(c[0], c[1]);
            w.getMapStorage().saveAllData();
            break;
        }
        case "pop": {
            int dim = Integer.parseInt(a[2]);
            WorldServer w = world(seed, dim, a[3], a.length <= 6 || !a[6].equals("0"), "", new File(a[5]));
            ChunkProviderServer cp = w.getChunkProvider();
            if (dim == 0) w.initialize(lastSettings);      /* the spawn search loads its chunks first, as the engine's does */
            for (int[] c : chunks(a[4])) cp.provideChunk(c[0], c[1]);
            cp.saveChunks(true);
            cp.flushToDisk();
            w.getMapStorage().saveAllData();
            w.getSaveHandler().saveWorldInfo(w.getWorldInfo());
            net.minecraft.world.storage.ThreadedFileIOBase.getThreadedIOInstance().waitForFinish();
            break;
        }
        case "find": {   /* SEED DIM TYPE NAME X Z [OPTIONS [FEATURES]]: what /locate asks, or the exception it hits */
            WorldServer w = world(seed, Integer.parseInt(a[2]), a[3], a.length <= 8 || !a[8].equals("0"), a.length > 7 ? a[7] : "", tmp());
            try {
                BlockPos p = gen(w).getNearestStructurePos(w, a[4], new BlockPos(Integer.parseInt(a[5]), 64, Integer.parseInt(a[6])), false);
                System.out.println("oracle: nearest " + a[4] + " " + p);
            } catch (RuntimeException e) {
                System.out.println("oracle: nearest " + a[4] + " threw " + e);
            }
            break;
        }
        case "debugstates": {   /* ChunkGeneratorDebug.ALL_VALID_STATES: "index id meta" per state */
            Field f = net.minecraft.world.gen.ChunkGeneratorDebug.class.getDeclaredField("ALL_VALID_STATES");
            f.setAccessible(true);
            @SuppressWarnings("unchecked")
            List<IBlockState> l = (List<IBlockState>) f.get(null);
            try (PrintStream out = new PrintStream(new FileOutputStream(a[2]))) {
                for (int i = 0; i < l.size(); i++)
                    out.println(i + " " + Block.getIdFromBlock(l.get(i).getBlock()) + " " + l.get(i).getBlock().getMetaFromState(l.get(i)));
            }
            break;
        }
        case "fixtures":
            fixtures(seed);
            break;
        default:
            throw new IllegalArgumentException(mode);
        }
        System.out.println("oracle: done");
        System.exit(0);
    }

    /* generateChunk's first half, stage by stage (the same calls in the same order, on the generator's own fields) */
    static void stages(WorldServer w, IChunkGenerator g, int x, int z, DataOutputStream out) throws Exception {
        if (g instanceof ChunkGeneratorOverworld) {
            Class<?> C = ChunkGeneratorOverworld.class;
            ChunkGeneratorOverworld o = (ChunkGeneratorOverworld) g;
            ((Random) field(o, C, "rand")).setSeed((long) x * 341873128712L + (long) z * 132897987541L);
            ChunkPrimer p = new ChunkPrimer();
            o.setBlocksInChunk(x, z, p);
            write(out, x, z, 0, data(p));
            Biome[] b = w.getBiomeProvider().getBiomes((Biome[]) field(o, C, "biomesForGeneration"), x * 16, z * 16, 16, 16);
            setField(o, C, "biomesForGeneration", b);
            o.replaceBiomeBlocks(x, z, p, b);
            write(out, x, z, 1, data(p));
            net.minecraft.world.gen.ChunkGeneratorSettings st = (net.minecraft.world.gen.ChunkGeneratorSettings) field(o, C, "settings");
            if (st.useCaves) ((MapGenBase) field(o, C, "caveGenerator")).generate(w, x, z, p);
            write(out, x, z, 2, data(p));
            if (st.useRavines) ((MapGenBase) field(o, C, "ravineGenerator")).generate(w, x, z, p);
            write(out, x, z, 3, data(p));
        } else if (g instanceof ChunkGeneratorHell) {
            Class<?> C = ChunkGeneratorHell.class;
            ChunkGeneratorHell h = (ChunkGeneratorHell) g;
            ((Random) field(h, C, "rand")).setSeed((long) x * 341873128712L + (long) z * 132897987541L);
            ChunkPrimer p = new ChunkPrimer();
            h.prepareHeights(x, z, p);
            write(out, x, z, 0, data(p));
            h.buildSurfaces(x, z, p);
            write(out, x, z, 1, data(p));
            ((MapGenBase) field(h, C, "genNetherCaves")).generate(w, x, z, p);
            write(out, x, z, 2, data(p));
        }
    }

    /* tests/test_gen.c test_vanilla_fixtures, part 2: a bare superflat world, three big trees from one WorldGenBigTree,
     * then a fossil on the first chunk of each rotation from chunk 20 on */
    static void fixtures(long seed) throws Exception {
        WorldServer w = world(seed, 0, "flat", false, "3;minecraft:bedrock,2*minecraft:dirt,minecraft:grass;1;", tmp());
        ChunkProviderServer cp = w.getChunkProvider();
        for (int x = -2; x <= 40; x++) for (int z = -2; z <= 12; z++) cp.provideChunk(x, z);
        net.minecraft.world.gen.feature.WorldGenBigTree bt = new net.minecraft.world.gen.feature.WorldGenBigTree(false);
        for (int k = 0; k < 3; k++) {
            boolean ok = bt.generate(w, new Random(k + 1), new BlockPos(8, 4, 8 + 48 * k));
            System.out.println(String.format("fixture big tree %d %b %08x", k, ok, boxHash(w, -8, 0, -8 + 48 * k, 24, 40, 24 + 48 * k)));
        }
        boolean[] seen = new boolean[4];
        for (int cx = 20; cx < 40; cx++) {
            int cz = 0;   /* Chunk.getRandomWithSeed(987234911), WorldGenFossils' first draw is the rotation */
            Random r = new Random(seed + (long) (cx * cx * 4987142) + (long) (cx * 5947611) + (long) (cz * cz) * 4392871L + (long) (cz * 389711) ^ 987234911L);
            int rot = r.nextInt(4);
            if (seen[rot]) continue;
            seen[rot] = true;
            new net.minecraft.world.gen.feature.WorldGenFossils().generate(w, new Random(0), new BlockPos(cx * 16, 0, cz * 16));
            System.out.println(String.format("fixture fossil chunk %d rotation %d %08x", cx, rot, boxHash(w, cx * 16, 0, 0, cx * 16 + 15, 40, 15)));
        }
    }
}

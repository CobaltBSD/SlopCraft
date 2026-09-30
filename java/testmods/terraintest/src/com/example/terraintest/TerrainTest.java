/* TerrainTest - a Forge mod that listens to Forge's terrain events and adds a fluid, as the acceptance test for the
 * layer's world-generation events and its Forge fluids (docs/manual ch. 19).
 *
 * Everything it does is written against the real Forge API. By default it only counts: every terrain event it sees
 * is counted, and the counts are logged when the server stops ("terraintest: ..."). What it changes is chosen in
 * config/terraintest.properties, so one world can be generated with vanilla's generation untouched and another with
 * a feature denied, a colour changed or a map generator replaced:
 *
 *   denyOre = COAL,IRON             OreGenEvent.GenerateMinable types to DENY
 *   denyDecorate = TREE,FLOWERS     DecorateBiomeEvent.Decorate types to DENY
 *   denyPopulate = LAKE,DUNGEON     PopulateChunkEvent.Populate types to DENY
 *   denySapling = true              SaplingGrowTreeEvent: no sapling grows into a tree
 *   grassColor = ff0000             BiomeEvent.GetGrassColor: every biome's grass this colour
 *   drawOnPre = 3                   PopulateChunkEvent.Pre: draw that many ints from the event's Random
 *   replaceCaves = true             InitMapGenEvent CAVE: a MapGenCaves of the mod's own (vanilla's code)
 *   replaceVillages = true          InitMapGenEvent VILLAGE: a MapGenVillage of the mod's own (vanilla's code)
 *   voidNether = true               ChunkGeneratorEvent.InitNoiseField: DENY with an empty field (the Nether is air)
 *   bareSurface = true              ChunkGeneratorEvent.ReplaceBiomeBlocks: DENY (no grass, dirt or sand: stone)
 *   dumpBiomes = true               log every biome's id, name and BiomeDictionary types when the server starts
 *
 * The fluid is "ttwater", a BlockFluidClassic of water's Material, with a bucket through Forge's universal bucket. */
package com.example.terraintest;

import java.io.File;
import java.io.FileInputStream;
import java.util.Arrays;
import java.util.HashSet;
import java.util.Properties;
import java.util.Set;
import java.util.concurrent.atomic.AtomicInteger;

import net.minecraft.block.Block;
import net.minecraft.block.material.Material;
import net.minecraft.item.Item;
import net.minecraft.item.ItemBlock;
import net.minecraft.util.ResourceLocation;
import net.minecraft.world.gen.MapGenBase;
import net.minecraft.world.gen.MapGenCaves;
import net.minecraft.world.gen.structure.MapGenVillage;
import net.minecraftforge.common.MinecraftForge;
import net.minecraftforge.event.RegistryEvent;
import net.minecraftforge.event.terraingen.BiomeEvent;
import net.minecraftforge.event.terraingen.ChunkGeneratorEvent;
import net.minecraftforge.event.terraingen.DecorateBiomeEvent;
import net.minecraftforge.event.terraingen.InitMapGenEvent;
import net.minecraftforge.event.terraingen.OreGenEvent;
import net.minecraftforge.event.terraingen.PopulateChunkEvent;
import net.minecraftforge.event.terraingen.SaplingGrowTreeEvent;
import net.minecraftforge.fluids.BlockFluidClassic;
import net.minecraftforge.fluids.Fluid;
import net.minecraftforge.fluids.FluidRegistry;
import net.minecraftforge.fml.common.Mod;
import net.minecraftforge.fml.common.event.FMLPreInitializationEvent;
import net.minecraftforge.fml.common.event.FMLServerStoppingEvent;
import net.minecraftforge.fml.common.eventhandler.Event;
import net.minecraftforge.fml.common.eventhandler.SubscribeEvent;

import org.apache.logging.log4j.Logger;

@Mod(modid = TerrainTest.MODID, name = "TerrainTest", version = "1.0.0")
public class TerrainTest {
    public static final String MODID = "terraintest";

    static {
        // the universal bucket has to be asked for before pre-initialisation: statically, as Forge says
        FluidRegistry.enableUniversalBucket();
    }

    static Logger log;
    static final Properties cfg = new Properties();
    static Set<String> denyOre = new HashSet<>(), denyDecorate = new HashSet<>(), denyPopulate = new HashSet<>();
    static boolean denySapling, replaceCaves, replaceVillages, voidNether, bareSurface;
    static int grassColor = -1, drawOnPre;

    static final AtomicInteger popPre = new AtomicInteger(), popPost = new AtomicInteger(), populate = new AtomicInteger(),
        decPre = new AtomicInteger(), decPost = new AtomicInteger(), decorate = new AtomicInteger(), orePre = new AtomicInteger(),
        orePost = new AtomicInteger(), ore = new AtomicInteger(), replace = new AtomicInteger(), noise = new AtomicInteger(),
        sapling = new AtomicInteger(), mapGen = new AtomicInteger(), grass = new AtomicInteger(), denied = new AtomicInteger(),
        caveCalls = new AtomicInteger(), villageCalls = new AtomicInteger();

    public static Fluid ttwater;
    public static Block ttwaterBlock;

    @Mod.EventHandler
    public void preInit(FMLPreInitializationEvent e) {
        log = e.getModLog();
        File f = new File(e.getModConfigurationDirectory(), "terraintest.properties");
        if (f.isFile()) {
            try (FileInputStream in = new FileInputStream(f)) { cfg.load(in); } catch (Exception ex) { log.warn("terraintest: {}: {}", f, ex); }
        }
        denyOre = set("denyOre");
        denyDecorate = set("denyDecorate");
        denyPopulate = set("denyPopulate");
        denySapling = Boolean.parseBoolean(cfg.getProperty("denySapling", "false"));
        replaceCaves = Boolean.parseBoolean(cfg.getProperty("replaceCaves", "false"));
        replaceVillages = Boolean.parseBoolean(cfg.getProperty("replaceVillages", "false"));
        voidNether = Boolean.parseBoolean(cfg.getProperty("voidNether", "false"));
        bareSurface = Boolean.parseBoolean(cfg.getProperty("bareSurface", "false"));
        String g = cfg.getProperty("grassColor", "").trim();
        if (!g.isEmpty()) grassColor = Integer.parseInt(g, 16);
        drawOnPre = Integer.parseInt(cfg.getProperty("drawOnPre", "0").trim());

        ttwater = new Fluid("ttwater", new ResourceLocation("minecraft", "blocks/water_still"), new ResourceLocation("minecraft", "blocks/water_flow"));
        FluidRegistry.registerFluid(ttwater);
        FluidRegistry.addBucketForFluid(ttwater);

        MinecraftForge.EVENT_BUS.register(new Handlers());
        MinecraftForge.TERRAIN_GEN_BUS.register(new TerrainHandlers());
        MinecraftForge.ORE_GEN_BUS.register(new OreHandlers());
        log.info("terraintest: listening; deny ore {} decorate {} populate {} sapling {}; grass {}; caves {} villages {}; voidNether {} bareSurface {} drawOnPre {}",
                 denyOre, denyDecorate, denyPopulate, denySapling, grassColor < 0 ? "-" : Integer.toHexString(grassColor),
                 replaceCaves, replaceVillages, voidNether, bareSurface, drawOnPre);
    }

    @Mod.EventHandler
    public void serverStarting(net.minecraftforge.fml.common.event.FMLServerStartingEvent e) {
        if (!Boolean.parseBoolean(cfg.getProperty("dumpBiomes", "false"))) return;
        for (net.minecraft.world.biome.Biome b : net.minecraftforge.fml.common.registry.ForgeRegistries.BIOMES.getValuesCollection()) {
            StringBuilder t = new StringBuilder();
            for (net.minecraftforge.common.BiomeDictionary.Type ty : net.minecraftforge.common.BiomeDictionary.getTypes(b)) t.append(' ').append(ty.getName());
            log.info("terraintest: biome {} {}{}", net.minecraft.world.biome.Biome.getIdForBiome(b), b.getRegistryName(), t);
        }
    }

    @Mod.EventHandler
    public void serverStopping(FMLServerStoppingEvent e) {
        log.info("terraintest: counts popPre={} popPost={} populate={} decPre={} decPost={} decorate={} orePre={} orePost={} ore={} replaceBiomeBlocks={} initNoiseField={} sapling={} initMapGen={} grassColor={} denied={} cavesGenerate={} villagesCalls={}",
                 popPre, popPost, populate, decPre, decPost, decorate, orePre, orePost, ore, replace, noise, sapling, mapGen, grass,
                 denied, caveCalls, villageCalls);
    }

    private static Set<String> set(String key) {
        Set<String> s = new HashSet<>();
        for (String v : cfg.getProperty(key, "").split(",")) if (!v.trim().isEmpty()) s.add(v.trim().toUpperCase());
        return s;
    }

    /** events posted on MinecraftForge.EVENT_BUS */
    public static class Handlers {
        @SubscribeEvent
        public void pre(PopulateChunkEvent.Pre e) {
            popPre.incrementAndGet();
            for (int i = 0; i < drawOnPre; i++) e.getRand().nextInt();
        }
        @SubscribeEvent public void post(PopulateChunkEvent.Post e) { popPost.incrementAndGet(); }
        @SubscribeEvent public void decPre(DecorateBiomeEvent.Pre e) { decPre.incrementAndGet(); }
        @SubscribeEvent public void decPost(DecorateBiomeEvent.Post e) { decPost.incrementAndGet(); }
        @SubscribeEvent
        public void replace(ChunkGeneratorEvent.ReplaceBiomeBlocks e) {
            replace.incrementAndGet();
            if (bareSurface && e.getWorld() != null && e.getWorld().provider.getDimension() == 0) { e.setResult(Event.Result.DENY); denied.incrementAndGet(); }
        }
        @SubscribeEvent
        public void noise(ChunkGeneratorEvent.InitNoiseField e) {
            noise.incrementAndGet();
            if (voidNether && e.getGen() instanceof net.minecraft.world.gen.ChunkGeneratorHell) {
                double[] f = e.getNoisefield() != null ? e.getNoisefield() : new double[e.getSizeX() * e.getSizeY() * e.getSizeZ()];
                Arrays.fill(f, -1.0);
                e.setNoisefield(f);
                e.setResult(Event.Result.DENY);
                denied.incrementAndGet();
            }
        }
        @SubscribeEvent
        public void grass(BiomeEvent.GetGrassColor e) {
            grass.incrementAndGet();
            if (grassColor >= 0) e.setNewColor(grassColor);
        }
        @SubscribeEvent
        public void blocks(RegistryEvent.Register<Block> e) {
            ttwaterBlock = new BlockFluidClassic(ttwater, Material.WATER).setRegistryName(MODID, "ttwater").setTranslationKey(MODID + ".ttwater");
            e.getRegistry().register(ttwaterBlock);
        }
        @SubscribeEvent
        public void items(RegistryEvent.Register<Item> e) {
            e.getRegistry().register(new ItemBlock(ttwaterBlock).setRegistryName(ttwaterBlock.getRegistryName()));
        }
    }

    /** events posted on MinecraftForge.TERRAIN_GEN_BUS */
    public static class TerrainHandlers {
        @SubscribeEvent
        public void populate(PopulateChunkEvent.Populate e) {
            populate.incrementAndGet();
            if (denyPopulate.contains(e.getType().name())) { e.setResult(Event.Result.DENY); denied.incrementAndGet(); }
        }
        @SubscribeEvent
        public void decorate(DecorateBiomeEvent.Decorate e) {
            decorate.incrementAndGet();
            if (denyDecorate.contains(e.getType().name())) { e.setResult(Event.Result.DENY); denied.incrementAndGet(); }
        }
        @SubscribeEvent
        public void sapling(SaplingGrowTreeEvent e) {
            sapling.incrementAndGet();
            if (denySapling) { e.setResult(Event.Result.DENY); denied.incrementAndGet(); }
        }
        @SubscribeEvent
        public void mapGen(InitMapGenEvent e) {
            mapGen.incrementAndGet();
            if (replaceCaves && e.getType() == InitMapGenEvent.EventType.CAVE) e.setNewGen(new CountingCaves());
            if (replaceVillages && e.getType() == InitMapGenEvent.EventType.VILLAGE) e.setNewGen(new CountingVillage());
        }
    }

    /** events posted on MinecraftForge.ORE_GEN_BUS */
    public static class OreHandlers {
        @SubscribeEvent public void pre(OreGenEvent.Pre e) { orePre.incrementAndGet(); }
        @SubscribeEvent public void post(OreGenEvent.Post e) { orePost.incrementAndGet(); }
        @SubscribeEvent
        public void ore(OreGenEvent.GenerateMinable e) {
            ore.incrementAndGet();
            if (denyOre.contains(e.getType().name())) { e.setResult(Event.Result.DENY); denied.incrementAndGet(); }
        }
    }

    /** vanilla's caves, run as the mod's own map generator (the layer then carves with this object's code) */
    public static class CountingCaves extends MapGenCaves {
        @Override
        public void generate(net.minecraft.world.World worldIn, int x, int z, net.minecraft.world.chunk.ChunkPrimer primer) {
            caveCalls.incrementAndGet();
            super.generate(worldIn, x, z, primer);
        }
    }

    /** vanilla's villages, run as the mod's own structure generator */
    public static class CountingVillage extends MapGenVillage {
        @Override
        public synchronized boolean generateStructure(net.minecraft.world.World worldIn, java.util.Random randomIn, net.minecraft.util.math.ChunkPos chunkCoord) {
            villageCalls.incrementAndGet();
            return super.generateStructure(worldIn, randomIn, chunkCoord);
        }
    }
}

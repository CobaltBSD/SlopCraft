/* ShimGen - generates the complete Forge 1.12.2 API shim: every public, protected and package-visible class,
 * field, method and constructor of vanilla 1.12.2 as Forge patches it, plus every class of Forge itself, as
 * Java source that compiles against the real third-party libraries.
 *
 * WHY GENERATE. The shim is what a Forge mod links against: net.minecraft.block.Block has to exist, with every
 * method a mod might call or override, under the name and signature the mod was compiled against. Writing that
 * by hand stopped at 272 classes; vanilla has 3,310 and Forge 1,434, and a mod that reaches for any one of the
 * missing ones fails to load. The authoritative list of what exists is the bytecode, so this reads the bytecode.
 *
 * WHAT IT READS, all of it local and none of it committed:
 *   --client     the vanilla client jar (notch-obfuscated), from the launcher's libraries/ tree
 *   --binpatches Forge's binary patches, unpacked (binpatches.pack.lzma -> .pack -> unpack200 -> this jar).
 *                Forge changes 1,131 vanilla classes: the methods it adds there (Block.getDrops, Item.
 *                initCapabilities, Entity.getCapability, ...) are as much Forge's API as its own classes are.
 *   --mcp        tools/mcp: joined.srg (notch -> SRG) and fields/methods/params.csv (SRG -> MCP names)
 *   --forge      Forge's universal jar: net.minecraftforge.* (vanilla members it names are SRG, remapped here)
 *   --forge-src  Forge's sources jar, for the real parameter names of Forge's own methods
 *   --hand       java/src: the hand-written shim. Where it declares a class, that class is kept as written and
 *                only the members it does not declare are added, so the wiring to the engine is never lost.
 *   --out        where the merged sources go (build/java/gen)
 *   --report     a coverage report: classes and members, generated vs hand-written
 *
 * WHAT A GENERATED MEMBER DOES. It links, and it does nothing: a method returns its type's zero value and a
 * constructor calls its superclass's with zeroes. It also calls slopcraft.forge.Stub.hit with its own number, so
 * the first time a mod reaches an unwired member the log says which one - that is how the wiring is prioritised,
 * by what real mods actually call rather than by guessing. The hand-written classes are where members do things.
 *
 * Built and run by java/Makefile's "gen" step with the JDK's own ASM and javac tree API, which need
 *   --add-exports java.base/jdk.internal.org.objectweb.asm{,.tree,.commons,.signature}=ALL-UNNAMED
 *   --add-exports jdk.compiler/com.sun.tools.javac.api=ALL-UNNAMED (not needed: the public com.sun.source API is)
 * on Java 9 and newer. On Java 8 there are no modules to export from: javac needs -XDignore.symbol.file to see the
 * JDK's ASM in rt.jar (its ct.sym hides jdk.internal) and lib/tools.jar on the class path for com.sun.source, and
 * the ASM there is 5.0, whose commons lack ClassRemapper - java/tools/jdk8 has it. So this file uses no API newer
 * than Java 8's and no ASM newer than 5.0's: ASM_API below, readAll, jdkLoader.
 */

import jdk.internal.org.objectweb.asm.ClassReader;
import jdk.internal.org.objectweb.asm.ClassWriter;
import jdk.internal.org.objectweb.asm.Opcodes;
import jdk.internal.org.objectweb.asm.Type;
import jdk.internal.org.objectweb.asm.commons.ClassRemapper;
import jdk.internal.org.objectweb.asm.commons.Remapper;
import jdk.internal.org.objectweb.asm.signature.SignatureReader;
import jdk.internal.org.objectweb.asm.signature.SignatureVisitor;
import jdk.internal.org.objectweb.asm.tree.AbstractInsnNode;
import jdk.internal.org.objectweb.asm.tree.AnnotationNode;
import jdk.internal.org.objectweb.asm.tree.FieldInsnNode;
import jdk.internal.org.objectweb.asm.tree.IntInsnNode;
import jdk.internal.org.objectweb.asm.tree.LdcInsnNode;
import jdk.internal.org.objectweb.asm.tree.MethodInsnNode;
import jdk.internal.org.objectweb.asm.tree.TypeInsnNode;
import jdk.internal.org.objectweb.asm.tree.VarInsnNode;
import jdk.internal.org.objectweb.asm.tree.ClassNode;
import jdk.internal.org.objectweb.asm.tree.FieldNode;
import jdk.internal.org.objectweb.asm.tree.InnerClassNode;
import jdk.internal.org.objectweb.asm.tree.MethodNode;

import com.sun.source.tree.ClassTree;
import com.sun.source.tree.CompilationUnitTree;
import com.sun.source.tree.ImportTree;
import com.sun.source.tree.MethodTree;
import com.sun.source.tree.Tree;
import com.sun.source.tree.VariableTree;
import com.sun.source.util.JavacTask;
import com.sun.source.util.SourcePositions;
import com.sun.source.util.Trees;

import javax.tools.JavaCompiler;
import javax.tools.JavaFileObject;
import javax.tools.SimpleJavaFileObject;
import javax.tools.StandardJavaFileManager;
import javax.tools.ToolProvider;

import java.io.*;
import java.net.URI;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.util.*;
import java.util.regex.*;
import java.util.zip.*;

public class ShimGen {

    /* The ASM API level of the visitors here. Only signature visitors use it, which behave the same at every level;
     * 5 is the newest the ASM inside Java 8 (5.0) knows, and every later one accepts it. */
    static final int ASM_API = Opcodes.ASM5;

    /* InputStream.readAllBytes is Java 9 */
    static byte[] readAll(InputStream in) throws IOException {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        byte[] buf = new byte[8192];
        for (int n; (n = in.read(buf)) > 0; ) out.write(buf, 0, n);
        return out.toByteArray();
    }

    /* The JDK's own classes and nothing else: the platform class loader on Java 9 and newer, which is the system
     * loader's parent there, and the extension loader, its parent on Java 8 (ClassLoader.getPlatformClassLoader is 9) */
    static ClassLoader jdkLoader() { return ClassLoader.getSystemClassLoader().getParent(); }

    /* MethodNode's (in)visibleAnnotableParameterCount are ASM 6: on Java 8's ASM 5 there is nothing to reset */
    static final java.lang.reflect.Field[] ANNOTABLE_COUNTS = annotableCounts();
    static java.lang.reflect.Field[] annotableCounts() {
        try {
            return new java.lang.reflect.Field[] {MethodNode.class.getField("invisibleAnnotableParameterCount"),
                                                  MethodNode.class.getField("visibleAnnotableParameterCount")};
        } catch (NoSuchFieldException asm5) {
            return new java.lang.reflect.Field[0];
        }
    }

    // ------------------------------------------------------------------ options

    static String clientJar, binpatchJar, mcpDir, forgeJar, forgeSrcJar, handDir, overlayDir, outDir, reportPath;
    static String realMcpDir, realSrgDir;
    /* the patched notch bytes of every surface class, by its MCP name: what the real-bytecode half is made from */
    static final Map<String, byte[]> sourceBytes = new HashMap<>();
    static List<String> libJars = new ArrayList<>();

    public static void main(String[] args) throws Exception {
        for (int i = 0; i < args.length; i++) {
            String a = args[i];
            switch (a) {
                case "--client": clientJar = args[++i]; break;
                case "--binpatches": binpatchJar = args[++i]; break;
                case "--mcp": mcpDir = args[++i]; break;
                case "--forge": forgeJar = args[++i]; break;
                case "--forge-src": forgeSrcJar = args[++i]; break;
                case "--hand": handDir = args[++i]; break;
                case "--overlay": overlayDir = args[++i]; break;
                case "--out": outDir = args[++i]; break;
                case "--report": reportPath = args[++i]; break;
                case "--lib": libJars.add(args[++i]); break;
                case "--real-mcp": realMcpDir = args[++i]; break;
                case "--real-srg": realSrgDir = args[++i]; break;
                default: die("unknown option " + a);
            }
        }
        if (clientJar == null || mcpDir == null || outDir == null) die("need --client, --mcp and --out");

        long t0 = System.nanoTime();
        loadMappings();
        Map<String, byte[]> notch = readJar(clientJar, n -> n.endsWith(".class"));
        log("vanilla: %d classes", notch.size());
        if (binpatchJar != null) applyBinpatches(notch);
        Map<String, ClassNode> classes = new TreeMap<>();
        for (Map.Entry<String, byte[]> e : notch.entrySet()) {
            ClassNode cn = remapNotch(e.getValue());
            if (cn.name.startsWith("net/minecraft/") || cn.name.startsWith("com/mojang/")) {
                classes.put(cn.name, cn);
                sourceBytes.put(cn.name, e.getValue());
            }
        }
        log("vanilla (MCP names, Forge-patched): %d classes", classes.size());
        if (forgeJar != null) {
            /* Forge's universal jar is reobfuscated to notch names like the client jar it patches: ForgeHooks
             * names EntityPlayer as "aed". So its classes go through the same notch remapper, and are first put in
             * the notch hierarchy so a Forge method overriding a vanilla one is found and renamed with it. */
            Map<String, byte[]> forge = readJar(forgeJar, n -> n.endsWith(".class") && n.startsWith("net/minecraftforge/"));
            for (byte[] b : forge.values()) {
                ClassNode raw = new ClassNode();
                new ClassReader(b).accept(raw, ClassReader.SKIP_CODE);
                notchNodes.put(raw.name, raw);
            }
            for (byte[] b : forge.values()) {
                ClassNode cn = remapNotch(b);
                classes.put(cn.name, cn);
                sourceBytes.put(cn.name, b);
            }
            log("forge: %d classes", forge.size());
        }
        if (forgeSrcJar != null) loadForgeParamNames();
        loadLibraryIndex();

        Model m = new Model(classes);
        m.build();
        m.normalize();
        HandWritten hw = handDir != null ? HandWritten.scan(Paths.get(handDir), m) : new HandWritten();
        Emitter em = new Emitter(m, hw);
        fullShim = realMcpDir != null && realSrgDir != null;
        hybrid = realMcpDir != null && realSrgDir != null;
        em.emitAll(Paths.get(outDir));
        if (hybrid) {
            emitReal(m, Paths.get(realMcpDir), Paths.get(realSrgDir));
            emitEnumOverrides(m, hw, Paths.get(realSrgDir).getParent().resolve("override-srg"));
            emitLwjglStandIns(Paths.get(realSrgDir).getParent().resolve("override-srg"), hw);
            sanitizeLibraries(Paths.get(realMcpDir).getParent().resolve("libs-compile"));
            vanillaResources(Paths.get(realSrgDir).getParent().resolve("vanilla-resources.jar"));
        }
        if (reportPath != null) em.report(Paths.get(reportPath));
        log("done in %.1f s", (System.nanoTime() - t0) / 1e9);
    }

    // ------------------------------------------------------------------ the hybrid: real bytecode vs the bridge

    static boolean hybrid;
    /** building the full shim (real classes beside the generated ones): known before emitting, unlike hybrid */
    static boolean fullShim;
    static final Set<String> HYBRID_DROP = new HashSet<>(Arrays.asList(
        "slopcraft/forge/VanillaTypes", "slopcraft/forge/SCBlockState"));

    /* Which classes are the engine's. The instances of these classes ARE game state that lives in the C engine -
     * the world and its chunks, every entity and tile entity, the server and its players, the connection, the
     * screens, the renderer, the sound system - so the Java side cannot run vanilla's code for them without
     * running a second simulation beside the first. They are generated (every member links) and hand-wired to the
     * engine where it matters.
     *
     * Everything else runs the real, Forge-patched vanilla and Forge bytecode from the local jars: those classes
     * hold values, not game state (BlockPos, NBT, text, attributes, damage sources, a Block or Item object - which
     * is a description of a kind of block, not a block in a world - the registries, the event types, capabilities,
     * config, the ore dictionary, loot tables, recipes). Running their real code is exact by construction.
     *
     * Where the line falls is decided per class, not per package, where a package mixes the two; each entry says
     * why. Nested classes go with their top-level class. */
    static final String[] ENGINE_PREFIXES = {
        // the client: the game object, the connection, screens, rendering, sound, input, particles
        "net/minecraft/client/Minecraft", "net/minecraft/client/multiplayer/", "net/minecraft/client/network/",
        "net/minecraft/client/gui/", "net/minecraft/client/audio/", "net/minecraft/client/settings/",
        "net/minecraft/client/entity/", "net/minecraft/client/particle/", "net/minecraft/client/resources/",
        "net/minecraft/client/shader/", "net/minecraft/client/main/", "net/minecraft/client/renderer/",
        "net/minecraft/client/LoadingScreenRenderer", "net/minecraft/client/ClientBrandRetriever",
        // entities and tile entities: the engine simulates every one of them
        "net/minecraft/entity/", "net/minecraft/tileentity/",
        // the world: the world objects, chunks, storage, border, generation, spawning, explosions, travel
        "net/minecraft/world/World", "net/minecraft/world/WorldServer", "net/minecraft/world/WorldServerMulti",
        "net/minecraft/world/WorldServerDemo", "net/minecraft/world/WorldProvider", "net/minecraft/world/WorldEntitySpawner",
        "net/minecraft/world/IWorldEventListener", "net/minecraft/world/ServerWorldEventHandler",
        "net/minecraft/world/Explosion", "net/minecraft/world/Teleporter", "net/minecraft/world/NextTickListEntry",
        "net/minecraft/world/DimensionType", "net/minecraft/world/GameRules",
        "net/minecraft/world/chunk/", "net/minecraft/world/border/", "net/minecraft/world/gen/structure/",
        "net/minecraft/world/storage/SaveHandler", "net/minecraft/world/storage/SaveHandlerMP",
        "net/minecraft/world/storage/WorldInfo", "net/minecraft/world/storage/DerivedWorldInfo",
        "net/minecraft/world/storage/MapStorage", "net/minecraft/world/storage/ISaveHandler",
        "net/minecraft/world/storage/SaveFormatOld", "net/minecraft/world/storage/ISaveFormat",
        "net/minecraft/world/storage/MapData",
        "net/minecraft/world/chunk/storage/", "net/minecraft/world/gen/ChunkGeneratorOverworld",
        "net/minecraft/world/gen/ChunkGeneratorHell", "net/minecraft/world/gen/ChunkGeneratorEnd",
        "net/minecraft/world/gen/ChunkGeneratorFlat", "net/minecraft/world/gen/ChunkGeneratorDebug",
        "net/minecraft/world/gen/ChunkProviderServer", "net/minecraft/world/gen/IChunkGenerator",
        // (ThreadedFileIOBase, vanilla's background file writer, is real: the engine saves its chunks itself, and
        // what a mod queues on it - ForgeChunkManager's forcedchunks.dat - is written by vanilla's own thread)
        // the server: its loop, its player list, its connection handling, its command manager (CommandHandler, which
        // it and Forge's ClientCommandHandler extend, is a map of commands and the code that runs one: real)
        "net/minecraft/server/MinecraftServer", "net/minecraft/server/management/PlayerList",
        "net/minecraft/server/management/PlayerInteractionManager", "net/minecraft/server/management/PlayerChunkMap",
        "net/minecraft/server/management/PlayerChunkMapEntry", "net/minecraft/server/integrated/",
        "net/minecraft/server/dedicated/", "net/minecraft/server/network/",
        "net/minecraft/network/NetHandlerPlayServer", "net/minecraft/network/NetworkManager",
        "net/minecraft/network/NetworkSystem", "net/minecraft/command/ServerCommandManager",
        // world-wide state the engine keeps
        "net/minecraft/scoreboard/Scoreboard", "net/minecraft/scoreboard/ServerScoreboard", "net/minecraft/village/VillageCollection", "net/minecraft/village/Village",
        // translation: the engine's language table, not the jar's lang files (which are not on the class path)
        "net/minecraft/util/text/translation/I18n", "net/minecraft/util/text/translation/LanguageMap",
        // Forge: the mod loader and lifecycle (the layer's own, written for SlopCraft), the event bus (Forge's
        // generates handler classes with ASM, which is not a library here), networking, dimensions, models,
        // renderers, and the client/server handlers that reach into the game object (ForgeChunkManager is Forge's
        // own code: slopcraft.forge.ChunkLoading gives its forced chunks to the engine)
        "net/minecraftforge/fml/common/Loader", "net/minecraftforge/fml/common/LoaderState",
        "net/minecraftforge/fml/common/FMLCommonHandler", "net/minecraftforge/fml/common/ModContainer",
        "net/minecraftforge/fml/common/FMLModContainer", "net/minecraftforge/fml/common/DummyModContainer",
        "net/minecraftforge/fml/common/MinecraftDummyContainer",
        "net/minecraftforge/fml/common/discovery/", "net/minecraftforge/fml/common/asm/",
        "net/minecraftforge/fml/common/eventhandler/EventBus", "net/minecraftforge/fml/common/eventhandler/ASMEventHandler",
        "net/minecraftforge/fml/common/event/",
        // networking: the channels, codecs, SimpleNetworkWrapper and FMLProxyPacket are Forge's real code on real
        // netty EmbeddedChannels; the registry (which opens each channel in the engine), the outbound handler (where
        // a packet leaves for the engine's connection), the handshake and FML's own internal handlers are the engine's
        "net/minecraftforge/fml/common/network/NetworkRegistry", "net/minecraftforge/fml/common/network/FMLOutboundHandler",
        "net/minecraftforge/fml/common/network/handshake/", "net/minecraftforge/fml/common/network/internal/FMLNetworkHandler",
        "net/minecraftforge/fml/common/network/internal/NetworkModHolder", "net/minecraftforge/fml/common/network/internal/EntitySpawnHandler",
        "net/minecraftforge/fml/common/network/internal/OpenGuiHandler", "net/minecraftforge/fml/common/network/internal/HandshakeCompletionHandler",
        "net/minecraftforge/fml/common/ProgressManager", "net/minecraftforge/fml/common/LoadController",
        "net/minecraftforge/fml/common/ModClassLoader",
        "net/minecraftforge/fml/common/ObfuscationReflectionHelper", "net/minecraftforge/fml/relauncher/FMLLaunchHandler",
        "net/minecraftforge/fml/relauncher/CoreModManager", "net/minecraftforge/fml/relauncher/FMLInjectionData",
        "net/minecraftforge/fml/client/", "net/minecraftforge/fml/server/",
        "net/minecraftforge/common/DimensionManager",
        "net/minecraftforge/common/ForgeModContainer", "net/minecraftforge/client/model/ModelLoader",
        "net/minecraftforge/client/ForgeHooksClient", "net/minecraftforge/client/ClientCommandHandler",
        "net/minecraftforge/client/GuiIngameForge", "net/minecraftforge/server/command/ForgeCommand",
        "net/minecraftforge/common/network/",
        // EnumHelper makes enum constants through sun.reflect's accessors, which Java 9 took away: a Java 17 one
        "net/minecraftforge/common/util/EnumHelper",
    };

    /* Inside the engine's packages, the classes that are values rather than state, and so run for real: an entity's
     * attributes and the attribute map that holds them, the AI task objects a constructor adds (the engine runs the
     * AI; the objects only have to exist), and the plain enums and registries an entity class names. */
    static final String[] REAL_EXCEPTIONS = {
        "net/minecraft/entity/ai/attributes/", "net/minecraft/entity/SharedMonsterAttributes", "net/minecraft/entity/ai/EntityAITasks",
        "net/minecraft/entity/EntityList",
        "net/minecraft/entity/EnumCreatureType", "net/minecraft/entity/EnumCreatureAttribute",
        "net/minecraft/entity/MoverType", "net/minecraft/entity/EntityLiving$SpawnPlacementType",
        "net/minecraft/entity/player/EnumPlayerModelParts", "net/minecraft/entity/player/PlayerCapabilities",
        "net/minecraft/entity/item/EntityPainting$EnumArt", "net/minecraft/entity/passive/HorseArmorType",
        "net/minecraft/client/renderer/block/model/", "net/minecraft/client/resources/I18n$",
        "net/minecraft/world/storage/loot/", "net/minecraft/world/GameRules$ValueType",
        // a tile entity is the mod's own object holding the mod's own state - the engine keeps only its record (NBT)
        // and asks it for that record (slopcraft.forge.Tiles) - so TileEntity and vanilla's subclasses run for real
        "net/minecraft/tileentity/",
        // MapStorage is WorldSavedData's file cache: real, over a save handler that only knows where the files are
        "net/minecraft/world/storage/MapStorage",
        // a sprite, a vertex format and a state mapper are values: the mods bake with them (slopcraft.forge.client.Models)
        "net/minecraft/client/renderer/texture/TextureAtlasSprite", "net/minecraft/client/renderer/vertex/",
        "net/minecraft/client/renderer/block/statemap/", "net/minecraft/client/renderer/EnumFaceDirection",
        // a ChunkPrimer is a mod generator's scratch array of block states (slopcraft.forge.Worldgen reads it back)
        "net/minecraft/world/chunk/ChunkPrimer",
        // and so are the section storages a generator may fill instead (Twilight Forest's fills
        // Chunk.getBlockStorageArray): a section, its palette container and nibble arrays are plain data
        "net/minecraft/world/chunk/storage/ExtendedBlockStorage", "net/minecraft/world/chunk/BlockStateContainer",
        "net/minecraft/world/chunk/BlockStatePaletteHashMap", "net/minecraft/world/chunk/BlockStatePaletteLinear",
        "net/minecraft/world/chunk/BlockStatePaletteRegistry", "net/minecraft/world/chunk/IBlockStatePalette",
        "net/minecraft/world/chunk/IBlockStatePaletteResizer", "net/minecraft/world/chunk/NibbleArray",
        // structures: a mod's MapGenStructure, its starts, components and bounding boxes (Twilight Forest's) are
        // its generator's own objects, which build through the World view; vanilla's structures stay the engine's
        // (its ChunkGeneratorOverworld is), so these classes only ever run a mod's structures
        "net/minecraft/world/gen/structure/",
        // a world border is a value (centre, size, listeners): World.getWorldBorder hands a mod one holding the
        // engine's border of that world to test positions against (Twilight Forest's teleporter)
        "net/minecraft/world/border/",
        // a resource pack is a jar or a folder read as files: a mod makes its own (IndustrialCraft's addon packs),
        // and the engine reads its assets through it (slopcraft.forge.client.SCResourceManager.packRead)
        "net/minecraft/client/resources/AbstractResourcePack", "net/minecraft/client/resources/FileResourcePack",
        "net/minecraft/client/resources/FolderResourcePack", "net/minecraft/client/resources/ResourcePackFileNotFoundException",
        // Forge's config screens (GuiConfig, its entry list, GuiSlider, GuiButtonExt, GuiUtils) and the scrolling
        // lists they are made of are screens drawn with the bridged drawing calls, as a mod's own are; the input they
        // read from LWJGL's Mouse and Keyboard is the engine's (java/full/org/lwjgl/input)
        "net/minecraftforge/fml/client/config/", "net/minecraftforge/fml/client/event/",
        "net/minecraft/client/gui/GuiSlot", "net/minecraft/client/gui/GuiListExtended",
        // a resource's metadata sections (a texture's animation, a pack's description) and the serializer that reads
        // them are values parsed from JSON: a mod's sprite loads its frames through them (TextureAtlasSprite)
        "net/minecraft/client/resources/data/",
        // the default skins by UUID are two resource names (Twilight Forest's giants wear the player's)
        "net/minecraft/client/resources/DefaultPlayerSkin",
        // a language is a value (code, region, name, bidi) the engine's LanguageManager hands out
        "net/minecraft/client/resources/Language",
        // FML's name remapper with no mapping loaded is the identity, which is exactly right here: the game runs under
        // MCP class names and SRG member names, so a coremod's transformer asking it to map (Mekanism's, Mixin's) gets
        // the name it gave. And a coremod's own access transformer is a subclass of Forge's real AccessTransformer
        // (IFMLLoadingPlugin.getAccessTransformerClass), which reads its rules file and widens as FML's does.
        "net/minecraftforge/fml/common/asm/transformers/deobf/", "net/minecraftforge/fml/common/asm/transformers/AccessTransformer",
        // Forge's white sprite, which an OBJ or a B3D model bakes its untextured faces with (Mekanism's)
        "net/minecraftforge/client/model/ModelLoader$White",
        // a villager's trades are values a mod builds its own professions' lists of (VillagerRegistry): the price
        // range and vanilla's trade kinds, real inside the villager the engine keeps
        "net/minecraft/entity/passive/EntityVillager$PriceInfo", "net/minecraft/entity/passive/EntityVillager$ITradeList",
        "net/minecraft/entity/passive/EntityVillager$EmeraldForItems", "net/minecraft/entity/passive/EntityVillager$ItemAndEmeraldToItem",
        "net/minecraft/entity/passive/EntityVillager$ListEnchantedBookForEmeralds",
        "net/minecraft/entity/passive/EntityVillager$ListEnchantedItemForEmeralds",
        "net/minecraft/entity/passive/EntityVillager$ListItemForEmeralds", "net/minecraft/entity/passive/EntityVillager$TreasureMapForEmeralds",
        // a map's data is a WorldSavedData of colours and decorations: vanilla's maps are the engine's own (maps.c),
        // so these only ever hold a mod's map (Twilight Forest's magic and maze maps, subclasses of it), which its
        // item fills on the server and sends in its own packet (slopcraft.forge.client.Maps draws it)
        "net/minecraft/world/storage/MapData",
        // the layers a mod's own RenderLivingBase adds (vanilla's armour, held item, head, arrows, elytra) and the
        // vanilla renderers a mod's projectile uses (RenderSnowball, RenderArrow) are drawing code over a model,
        // the recorded GlStateManager / Tessellator calls and the engine's item models (ItemRenderer.renderItemSide)
        "net/minecraft/client/renderer/entity/layers/", "net/minecraft/client/renderer/entity/RenderSnowball",
        "net/minecraft/client/renderer/entity/RenderArrow", "net/minecraft/client/renderer/entity/RenderTippedArrow",
        "net/minecraft/client/renderer/entity/RenderSpectralArrow",
        // and vanilla's mob renderers, which a mod hands its own variant of a vanilla mob (Mekanism's baby skeleton
        // is drawn by RenderSkeleton): a constructor that builds the model and its layers, the skin, the scale
        "net/minecraft/client/renderer/entity/RenderSkeleton", "net/minecraft/client/renderer/entity/RenderStray",
        "net/minecraft/client/renderer/entity/RenderWitherSkeleton",
        "net/minecraft/client/renderer/entity/RenderZombie", "net/minecraft/client/renderer/entity/RenderHusk",
        "net/minecraft/client/renderer/entity/RenderZombieVillager",
        "net/minecraft/client/renderer/entity/RenderPigZombie",
        "net/minecraft/client/renderer/entity/RenderGiantZombie", "net/minecraft/client/renderer/entity/RenderSpider",
        "net/minecraft/client/renderer/entity/RenderCaveSpider", "net/minecraft/client/renderer/entity/RenderCreeper",
        "net/minecraft/client/renderer/entity/RenderEnderman", "net/minecraft/client/renderer/entity/RenderEndermite",
        "net/minecraft/client/renderer/entity/RenderSilverfish", "net/minecraft/client/renderer/entity/RenderBlaze",
        "net/minecraft/client/renderer/entity/RenderSlime", "net/minecraft/client/renderer/entity/RenderMagmaCube",
        "net/minecraft/client/renderer/entity/RenderGhast", "net/minecraft/client/renderer/entity/RenderWitch",
        "net/minecraft/client/renderer/entity/RenderCow", "net/minecraft/client/renderer/entity/RenderPig",
        "net/minecraft/client/renderer/entity/RenderChicken", "net/minecraft/client/renderer/entity/RenderSheep",
        "net/minecraft/client/renderer/entity/RenderOcelot",
        "net/minecraft/client/renderer/entity/RenderRabbit", "net/minecraft/client/renderer/entity/RenderSquid",
        "net/minecraft/client/renderer/entity/RenderBat", "net/minecraft/client/renderer/entity/RenderPolarBear",
        "net/minecraft/client/renderer/entity/RenderIronGolem", "net/minecraft/client/renderer/entity/RenderSnowMan",
        "net/minecraft/client/renderer/entity/RenderMooshroom", "net/minecraft/client/renderer/entity/RenderVex",
        "net/minecraft/client/renderer/entity/RenderEvoker", "net/minecraft/client/renderer/entity/RenderVindicator",
        "net/minecraft/client/renderer/entity/RenderIllusionIllager",
        "net/minecraft/client/renderer/entity/RenderParrot", "net/minecraft/client/renderer/entity/RenderVillager",
        // and vanilla's tile entity renderers a mod hands its own chest, sign or bed (the Aether's chests are
        // TileEntityChestRenderer's; Prefab's item chests go through ChestRenderer): models drawn with the recorded
        // GlStateManager and texture calls, like a mod's own renderer
        "net/minecraft/client/renderer/tileentity/TileEntityChestRenderer",
        "net/minecraft/client/renderer/tileentity/TileEntityEnderChestRenderer",
        "net/minecraft/client/renderer/tileentity/TileEntitySignRenderer",
        "net/minecraft/client/renderer/tileentity/TileEntityBedRenderer",
        "net/minecraft/client/renderer/tileentity/TileEntityShulkerBoxRenderer",
        "net/minecraft/client/renderer/ChestRenderer",
        // the vanilla container screens over an IInventory that a mod's IGuiHandler hands back for its own tile
        // entity (Twilight Forest's cinder furnace is a GuiFurnace): screens drawn with the bridged GUI calls
        "net/minecraft/client/gui/inventory/GuiFurnace", "net/minecraft/client/gui/inventory/GuiChest",
        "net/minecraft/client/gui/inventory/GuiDispenser", "net/minecraft/client/gui/GuiHopper",
        "net/minecraft/client/gui/inventory/GuiBrewingStand",
        // vanilla's small screens and widgets a mod makes for itself (a confirmation, a link, a label, an image or a
        // toggle button, a slider): plain subclasses of the engine's GuiScreen and GuiButton, drawn through them
        "net/minecraft/client/gui/GuiYesNo", "net/minecraft/client/gui/GuiConfirmOpenLink", "net/minecraft/client/gui/GuiLabel",
        "net/minecraft/client/gui/GuiButtonImage", "net/minecraft/client/gui/GuiButtonToggle", "net/minecraft/client/gui/GuiSlider",
        "net/minecraft/client/gui/GuiListButton", "net/minecraft/client/gui/GuiLockIconButton", "net/minecraft/client/gui/GuiOptionButton",
        "net/minecraft/client/gui/GuiPageButtonList", "net/minecraft/client/gui/GuiErrorScreen", "net/minecraft/client/gui/GuiYesNoCallback",
        // Entities a mod's own code simulates (slopcraft.forge.Sim): a Forge mod's entity class runs as the Java it
        // is, and so do the vanilla classes it extends - its AI tasks and their move, look and jump helpers, the path
        // finder, EntityMob's attack, EntitySpider's climbing, EntityThrowable's flight, MultiPartEntityPart. Only
        // the three classes every entity passes through (Entity, EntityLivingBase, EntityLiving) and the players stay
        // the engine's views, wired by hand (with vanilla's own bodies for what they leave unwired: Transplant.java).
        // A view of an engine entity of one of these classes is still made the same way; its own methods then read
        // the view's own state where they used to do nothing.
        "net/minecraft/entity/ai/", "net/minecraft/entity/boss/", "net/minecraft/entity/monster/",
        "net/minecraft/entity/passive/", "net/minecraft/entity/projectile/", "net/minecraft/entity/item/",
        "net/minecraft/entity/effect/", "net/minecraft/entity/EntityAgeable", "net/minecraft/entity/EntityAreaEffectCloud",
        "net/minecraft/entity/EntityBodyHelper", "net/minecraft/entity/EntityCreature", "net/minecraft/entity/EntityFlying",
        "net/minecraft/entity/EntityHanging", "net/minecraft/entity/EntityLeashKnot", "net/minecraft/entity/MultiPartEntityPart",
        "net/minecraft/entity/EntitySpawnPlacementRegistry", "net/minecraft/entity/NpcMerchant",
        // a villager's trades (ITradeList and vanilla's kinds of it, PriceInfo) are values a mod's career builds its
        // own from (IndustrialCraft's, Quark's): real, inside the engine's villager
        "net/minecraft/entity/passive/EntityVillager$ITradeList", "net/minecraft/entity/passive/EntityVillager$PriceInfo",
        "net/minecraft/entity/passive/EntityVillager$EmeraldForItems", "net/minecraft/entity/passive/EntityVillager$ListItemForEmeralds",
        "net/minecraft/entity/passive/EntityVillager$ItemAndEmeraldToItem", "net/minecraft/entity/passive/EntityVillager$ListEnchantedItemForEmeralds",
        "net/minecraft/entity/passive/EntityVillager$ListEnchantedBookForEmeralds", "net/minecraft/entity/passive/EntityVillager$TreasureMapForEmeralds",
        // GlStateManager's caches of GL state (vanilla's bodies of what the layer does not write by hand keep them, over
        // the GL11 stand-in that records), and the options a GameSettings lists
        "net/minecraft/client/renderer/GlStateManager$AlphaState", "net/minecraft/client/renderer/GlStateManager$BlendState",
        "net/minecraft/client/renderer/GlStateManager$BooleanState", "net/minecraft/client/renderer/GlStateManager$ClearState",
        "net/minecraft/client/renderer/GlStateManager$Color", "net/minecraft/client/renderer/GlStateManager$ColorLogicState",
        "net/minecraft/client/renderer/GlStateManager$ColorMask", "net/minecraft/client/renderer/GlStateManager$ColorMaterialState",
        "net/minecraft/client/renderer/GlStateManager$CullState", "net/minecraft/client/renderer/GlStateManager$DepthState",
        "net/minecraft/client/renderer/GlStateManager$FogState", "net/minecraft/client/renderer/GlStateManager$PolygonOffsetState",
        "net/minecraft/client/renderer/GlStateManager$StencilFunc", "net/minecraft/client/renderer/GlStateManager$StencilState",
        "net/minecraft/client/renderer/GlStateManager$TexGenCoord", "net/minecraft/client/renderer/GlStateManager$TexGenState",
        "net/minecraft/client/renderer/GlStateManager$TextureState", "net/minecraft/client/settings/GameSettings$Options",
        "net/minecraft/client/renderer/GlStateManager$Profile",
        // the view frustum a mod culls against: it reads the projection and modelview with GlStateManager.getFloat
        // (slopcraft.forge.client.Draw: the engine's matrices)
        "net/minecraft/client/renderer/culling/",
        // screens and widgets a mod builds its own from, drawn with the bridged drawing calls like its own screens
        "net/minecraft/client/gui/GuiLabel", "net/minecraft/client/gui/GuiYesNo", "net/minecraft/client/gui/GuiConfirmOpenLink",
        "net/minecraftforge/fml/client/GuiScrollingList", "net/minecraftforge/fml/client/DefaultGuiFactory",
        // a language's code, name and region (LanguageManager is the engine's list of them)
        "net/minecraft/client/resources/Language",
        // the toasts a mod shows (Minecraft.getToastGui: vanilla's queue of them, drawn over the HUD by
        // slopcraft.forge.client.Draw through the recorded calls); the engine shows its own advancement toasts itself
        "net/minecraft/client/gui/toasts/",
    };

    /* Classes under a REAL_EXCEPTIONS prefix that stay the engine's all the same: they have hand-written views the
     * engine's state is read through (an item on the ground, the sheep's fleece, a villager's trades), or stand for
     * GL objects the layer does not report (a VertexBuffer, kept as vertices the recording draws). */
    static final Set<String> ENGINE_FORCED = new HashSet<>(Arrays.asList(
        "net/minecraft/entity/item/EntityItem", "net/minecraft/entity/item/EntityXPOrb", "net/minecraft/entity/item/EntityBoat",
        "net/minecraft/entity/effect/EntityLightningBolt", "net/minecraft/entity/passive/EntitySheep",
        "net/minecraft/entity/passive/EntityVillager", "net/minecraft/client/renderer/vertex/VertexBuffer"));

    /* The engine's classes java/tools/Transplant.java gives vanilla's own bodies (java/tools/transplant-classes.txt):
     * their vanilla overrides of a hand-written superclass's methods are generated too, so they get theirs
     * (EntityLiving.applyEntityAttributes over EntityLivingBase's). */
    static final Set<String> TRANSPLANTED = new HashSet<>();
    static {
        try {
            for (String l : Files.readAllLines(Paths.get("java/tools/transplant-classes.txt"), StandardCharsets.UTF_8)) {
                l = l.trim();
                if (l.isEmpty() || l.startsWith("#")) continue;
                // ("stubs <class>": its stubs get vanilla's bodies, but it is not given vanilla's overrides)
                if (l.startsWith("stubs ")) continue;
                if (!l.endsWith("/")) TRANSPLANTED.add(l);
            }
        } catch (IOException e) { /* none */ }
    }

    /* The engine's members that do nothing BY DESIGN (java/tools/engine-noops.txt, "owner name" or "owner *"): GL
     * state a mod sets around its drawing, which has no GL context in the JVM to set (the engine replays what a mod
     * draws with its own state). Generated as every stub is, but not reported as unwired when reached. */
    static final List<String[]> SILENT = new ArrayList<>();
    static {
        try {
            for (String l : Files.readAllLines(Paths.get("java/tools/engine-noops.txt"), StandardCharsets.UTF_8)) {
                l = l.trim();
                if (l.isEmpty() || l.startsWith("#")) continue;
                String[] p = l.split("\\s+");
                if (p.length == 2) SILENT.add(p);
            }
        } catch (IOException e) { /* none */ }
    }

    static boolean silent(String owner, String member) {
        for (String[] p : SILENT) if (p[0].equals(owner) && (p[1].equals("*") || p[1].equals(member))) return true;
        return false;
    }

    /* An entry ending in / is a package and everything under it; any other entry is exactly one class. */
    static boolean engineOwned(String internal) {
        String top = internal.indexOf('$') > 0 ? internal.substring(0, internal.indexOf('$')) : internal;
        // (a nested class named exactly in REAL_EXCEPTIONS is real even inside a forced one: a villager's trades)
        if (ENGINE_FORCED.contains(top) && !(internal != top && java.util.Arrays.asList(REAL_EXCEPTIONS).contains(internal))) return true;
        for (String p : REAL_EXCEPTIONS) {
            if (p.endsWith("/") ? top.startsWith(p) : (internal.equals(p) || internal.startsWith(p + "$") || top.equals(p))) return false;
        }
        for (String p : ENGINE_PREFIXES) {
            if (p.endsWith("/") ? top.startsWith(p) : top.equals(p)) return true;
        }
        return false;
    }


    /* A hand-written class of the surface is used in the hybrid build only where the class is the engine's: a
     * hand-written BlockPos or NBTTagCompound was the best that could be done without the real one, and the real
     * one is now available. slopcraft.* and the handful of non-surface helpers are always used. */
    static boolean useHandWritten(String internal, Model m) {
        return !hybrid || !m.classes.containsKey(internal) || engineOwned(internal);
    }

    /* The real half: every surface class that is not the engine's, with its code, twice - under MCP names, for
     * javac to compile the engine's classes and the test mods against, and under SRG names, which is what runs
     * (a released mod is compiled against SRG names, and so is FML's own runtime). Access is what Model.normalize
     * made it: Forge's access transformer is applied here exactly as FML applies it as each class loads. */
    static void emitReal(Model m, Path mcpOut, Path srgOut) throws IOException {
        int n = 0;
        Path engineOut = mcpOut.getParent().resolve("engine-real-mcp");
        for (Map.Entry<String, ClassNode> e : m.classes.entrySet()) {
            String name = e.getKey();
            if (name.endsWith("/package-info")) continue;
            boolean engine = engineOwned(name);
            // the engine's classes' own bytecode too, under MCP names, for java/tools/Transplant.java (the bodies of
            // the classes it transplants into, and every engine class's private fields, which it adds for reflection)
            byte[] src = sourceBytes.get(name);
            if (src == null) continue;
            ClassNode norm = e.getValue();
            for (boolean srg : engine ? new boolean[] {false} : new boolean[] {false, true}) {
                ClassNode full = new ClassNode();
                new ClassReader(src).accept(new ClassRemapper(full, srg ? NOTCH_SRG : NOTCH), 0);
                full.access = norm.access;
                for (int i = 0; i < full.fields.size() && i < norm.fields.size(); i++) full.fields.get(i).access = norm.fields.get(i).access;
                for (int i = 0; i < full.methods.size() && i < norm.methods.size(); i++) full.methods.get(i).access = norm.methods.get(i).access;
                for (InnerClassNode ic : full.innerClasses) {
                    Integer a = m.innerAccess.get(ic.name);
                    if (a != null) ic.access = a;
                }
                // the copy javac compiles against loses its parameter annotations: javac 17 refuses the tables older
                // compilers wrote for constructors with synthetic parameters ("bad RuntimeInvisibleParameterAnnotations
                // attribute"), where the JVM that runs the SRG copy does not care
                if (!srg) stripParameterAnnotations(full);
                ClassWriter cw = new ClassWriter(0);
                full.accept(cw);
                Path dst = (engine ? engineOut : srg ? srgOut : mcpOut).resolve(name + ".class");
                Files.createDirectories(dst.getParent());
                Files.write(dst, cw.toByteArray());
            }
            n++;
        }
        log("real bytecode: %d classes (MCP and SRG)", n);
    }

    /* An engine-owned enum is a value all the same, and real code needs it to be the real one: BlockStructure's
     * state reads TileEntityStructure.Mode.getById, a PropertyEnum reads every constant's getName. The source the
     * engine's classes are compiled from declares it (so javac and mods see the same members), and at run time its
     * real bytecode replaces what javac made of that source: the jar gets override-srg last. Not for an enum the
     * build writes by hand (DimensionType), and not for one whose static initializer reaches into another
     * engine-owned class - that would run a stub while the enum loads, and fail where the source version works. */
    static void emitEnumOverrides(Model m, HandWritten hw, Path out) throws IOException {
        int n = 0, kept = 0;
        if (Files.isDirectory(out))
            try (java.util.stream.Stream<Path> w = Files.walk(out)) {
                for (Path q : w.sorted(Comparator.reverseOrder()).toArray(Path[]::new)) Files.delete(q);
            }
        Files.createDirectories(out);
        for (Map.Entry<String, ClassNode> e : m.classes.entrySet()) {
            String name = e.getKey();
            ClassNode norm = e.getValue();
            if (!engineOwned(name) || hw.hasClass(name)) continue;
            if ((norm.access & Opcodes.ACC_ENUM) == 0 || !"java/lang/Enum".equals(norm.superName)) continue;
            byte[] src = sourceBytes.get(name);
            if (src == null) continue;
            ClassNode full = new ClassNode();
            new ClassReader(src).accept(new ClassRemapper(full, NOTCH_SRG), 0);
            // the static initializer, checked under MCP names (engineOwned speaks them)
            ClassNode mcp = new ClassNode();
            new ClassReader(src).accept(new ClassRemapper(mcp, NOTCH), 0);
            boolean ok = true;
            for (MethodNode mn : mcp.methods) {
                if (!mn.name.equals("<clinit>")) continue;
                for (AbstractInsnNode in : mn.instructions.toArray()) {
                    String owner = in instanceof MethodInsnNode ? ((MethodInsnNode) in).owner
                                 : in instanceof FieldInsnNode ? ((FieldInsnNode) in).owner : null;
                    if (owner == null || owner.equals(name) || owner.startsWith(name + "$")) continue;
                    if (owner.startsWith("[")) continue;
                    if (engineOwned(owner)) { ok = false; break; }
                }
            }
            if (!ok) { kept++; continue; }
            full.access = norm.access;
            for (int i = 0; i < full.fields.size() && i < norm.fields.size(); i++) full.fields.get(i).access = norm.fields.get(i).access;
            for (int i = 0; i < full.methods.size() && i < norm.methods.size(); i++) full.methods.get(i).access = norm.methods.get(i).access;
            for (InnerClassNode ic : full.innerClasses) {
                Integer a = m.innerAccess.get(ic.name);
                if (a != null) ic.access = a;
            }
            ClassWriter cw = new ClassWriter(0);
            full.accept(cw);
            Path dst = out.resolve(name + ".class");        // SRG names: a class keeps its MCP name, only members change
            Files.createDirectories(dst.getParent());
            Files.write(dst, cw.toByteArray());
            n++;
            // a constant with a body is an anonymous subclass the source never declared: it comes along as it is
            for (Map.Entry<String, byte[]> a : sourceBytes.entrySet()) {
                String an = a.getKey();
                if (!an.startsWith(name + "$") || !Character.isDigit(an.charAt(name.length() + 1))) continue;
                ClassNode ac = new ClassNode();
                new ClassReader(a.getValue()).accept(new ClassRemapper(ac, NOTCH_SRG), 0);
                ClassWriter aw = new ClassWriter(0);
                ac.accept(aw);
                Files.write(out.resolve(an + ".class"), aw.toByteArray());
            }
        }
        log("engine-owned enums run as vanilla's bytecode: %d (%d kept as source: their initializer reaches the engine)", n, kept);
        // A nested class that REAL_EXCEPTIONS makes real inside an engine-owned top-level class (EntityLiving's
        // SpawnPlacementType, EntityPainting's EnumArt) is also declared by that class's generated source, whose
        // javac output would land on top of the real bytecode in the jar: the real one goes into override-srg too.
        Path realSrg = out.getParent().resolve("real-srg");
        int nested = 0;
        for (String name : m.classes.keySet()) {
            int d = name.indexOf('$');
            if (d < 0 || engineOwned(name) || !engineOwned(name.substring(0, d))) continue;
            Path src = realSrg.resolve(name + ".class");
            if (!Files.isRegularFile(src)) continue;
            Path dst = out.resolve(name + ".class");
            Files.createDirectories(dst.getParent());
            Files.copy(src, dst, java.nio.file.StandardCopyOption.REPLACE_EXISTING);
            nested++;
        }
        log("real nested classes of engine-owned classes: %d", nested);
    }

    /* LWJGL's native half. There is no OpenAL device or window in the JVM - the engine has them - and LWJGL's own
     * classes load their native library as soon as one is touched (Sys's initializer), so a mod that reads
     * Display.getWidth() would get UnsatisfiedLinkError out of its handler. So every class of org.lwjgl.input,
     * org.lwjgl.openal and the window side of org.lwjgl.opengl that is not hand-written (Keyboard and Mouse are:
     * java/full/org/lwjgl) and is not a plain value (DisplayMode, PixelFormat, the exceptions), and org.lwjgl.Sys,
     * is written here as bytecode with the real class's every member: the constants with their values, every method
     * doing nothing and returning zero - or answering from the engine where LWJGL_BRIDGE says so (the window size,
     * the clock). The jar takes them last, so they come before LWJGL's own jar on the class path.
     *
     * OpenGL: the layer reports GL 1.4 and no extension with entry points (java/full/org/lwjgl/opengl: GLContext,
     * ContextCapabilities, from slopcraft.forge.client.GLInfo), so GL11 to GL14 are real: LWJGL's own bytecode over
     * natives the engine implements on its context (slopcraft.forge.client.GLBridge, src/forge/forge_gl_natives.inc),
     * each public method beginning with GLBridge.sync() - false off the game's thread or with no context, when it
     * returns zero as a stand-in would - except the ones of the same name and signature as a method of the class's
     * recorder (slopcraft.forge.client.GL11Recorder ... GL14Recorder, java/tools/gen_gl11.py), which call it instead:
     * the matrix stack, the state GlStateManager has calls for, immediate mode and texture objects, recorded with the
     * drawing vanilla's calls record. Every other GL class (GL15 and later, the extensions) is LWJGL's own from its
     * jar, whose functions have no address here: a call throws IllegalStateException ("Function is not supported"),
     * as LWJGL does on a card without them - which is what the capabilities say. The classes GL11 to GL14 need and
     * nothing else does (GLChecks, the state tracker) come from LWJGL's jar as they are too. */
    static final Map<String, String> LWJGL_BRIDGE = new HashMap<>();
    static {
        String b = "slopcraft/forge/LwjglBridge.";
        LWJGL_BRIDGE.put("org/lwjgl/Sys.getTime()J", b + "time()J");
        LWJGL_BRIDGE.put("org/lwjgl/Sys.getTimerResolution()J", b + "timerResolution()J");
        LWJGL_BRIDGE.put("org/lwjgl/Sys.getVersion()Ljava/lang/String;", b + "version()Ljava/lang/String;");
        LWJGL_BRIDGE.put("org/lwjgl/Sys.is64Bit()Z", b + "is64Bit()Z");
        LWJGL_BRIDGE.put("org/lwjgl/Sys.getClipboard()Ljava/lang/String;", b + "clipboard()Ljava/lang/String;");
        LWJGL_BRIDGE.put("org/lwjgl/opengl/Display.getWidth()I", b + "displayWidth()I");
        LWJGL_BRIDGE.put("org/lwjgl/opengl/Display.getHeight()I", b + "displayHeight()I");
        LWJGL_BRIDGE.put("org/lwjgl/opengl/Display.isActive()Z", b + "yes()Z");
        LWJGL_BRIDGE.put("org/lwjgl/opengl/Display.isCreated()Z", b + "yes()Z");
        LWJGL_BRIDGE.put("org/lwjgl/opengl/Display.isVisible()Z", b + "yes()Z");
        LWJGL_BRIDGE.put("org/lwjgl/opengl/Display.isCurrent()Z", b + "yes()Z");
        LWJGL_BRIDGE.put("org/lwjgl/opengl/Display.getTitle()Ljava/lang/String;", b + "title()Ljava/lang/String;");
        LWJGL_BRIDGE.put("org/lwjgl/opengl/Display.getDisplayMode()Lorg/lwjgl/opengl/DisplayMode;", b + "displayMode()Lorg/lwjgl/opengl/DisplayMode;");
        LWJGL_BRIDGE.put("org/lwjgl/opengl/Display.getDesktopDisplayMode()Lorg/lwjgl/opengl/DisplayMode;", b + "displayMode()Lorg/lwjgl/opengl/DisplayMode;");
        LWJGL_BRIDGE.put("org/lwjgl/opengl/Display.getPixelScaleFactor()F", b + "one()F");
    }
    /* org.lwjgl.opengl classes taken from LWJGL's jar as they are: what its GL classes need around them */
    static final Set<String> LWJGL_GL_SUPPORT = new HashSet<>(Arrays.asList(
        "org/lwjgl/opengl/APIUtil", "org/lwjgl/opengl/BaseReferences", "org/lwjgl/opengl/CallbackUtil",
        "org/lwjgl/opengl/FastIntMap", "org/lwjgl/opengl/GLChecks",
        "org/lwjgl/opengl/GLSync", "org/lwjgl/opengl/References", "org/lwjgl/opengl/ReferencesStack",
        "org/lwjgl/opengl/StateStack", "org/lwjgl/opengl/StateTracker"));

    static boolean glFunctionClass(ClassNode cn) {
        for (MethodNode m : cn.methods) if ((m.access & Opcodes.ACC_NATIVE) != 0 && m.name.startsWith("ngl")) return true;
        return false;
    }

    /* the GL classes that are real: the core versions the layer reports */
    static final Set<String> LWJGL_GL_REAL = new HashSet<>(Arrays.asList(
        "org/lwjgl/opengl/GL11", "org/lwjgl/opengl/GL12", "org/lwjgl/opengl/GL13", "org/lwjgl/opengl/GL14"));

    /* the methods a GL class's recorder (slopcraft.forge.client.GL11Recorder ...) stands in for, as name + descriptor
     * (gen_gl11.py writes it from javap's types) */
    static Set<String> glRecorded(String glClass) throws IOException {
        Set<String> out = new HashSet<>();
        String simple = glClass.substring(glClass.lastIndexOf('/') + 1);
        Path p = overlayDir == null ? null : Paths.get(overlayDir, "slopcraft/forge/client/" + simple + "Recorder.java");
        if (p == null || !Files.isRegularFile(p)) return out;
        Pattern m = Pattern.compile("public static ([\\w.\\[\\]]+) (gl\\w+)\\(([^)]*)\\)");
        for (String line : Files.readAllLines(p, StandardCharsets.UTF_8)) {
            Matcher x = m.matcher(line);
            if (!x.find()) continue;
            StringBuilder d = new StringBuilder("(");
            for (String a : x.group(3).split(",")) {
                a = a.trim();
                if (a.isEmpty()) continue;
                d.append(javaTypeDesc(a.substring(0, a.lastIndexOf(' ')).trim()));
            }
            d.append(')').append(javaTypeDesc(x.group(1)));
            out.add(x.group(2) + d);
        }
        return out;
    }

    static String javaTypeDesc(String t) {
        if (t.endsWith("[]")) return "[" + javaTypeDesc(t.substring(0, t.length() - 2));
        switch (t) {
            case "void": return "V"; case "int": return "I"; case "float": return "F"; case "double": return "D";
            case "boolean": return "Z"; case "byte": return "B"; case "short": return "S"; case "long": return "J"; case "char": return "C";
            default: return "L" + t.replace('.', '/') + ";";
        }
    }

    /* a GL class of LWJGL's, real: its public methods guarded by GLBridge.sync(), its recorded ones forwarding to its
     * recorder */
    static void emitRealGl(ClassNode cn, Path out) throws IOException {
        Set<String> recorded = glRecorded(cn.name);
        String recorder = "slopcraft/forge/client/" + cn.name.substring(cn.name.lastIndexOf('/') + 1) + "Recorder";
        for (MethodNode mn : cn.methods) {
            if ((mn.access & Opcodes.ACC_NATIVE) != 0 || (mn.access & Opcodes.ACC_ABSTRACT) != 0) continue;
            if (recorded.contains(mn.name + mn.desc) && (mn.access & Opcodes.ACC_STATIC) != 0) {
                jdk.internal.org.objectweb.asm.tree.InsnList l = new jdk.internal.org.objectweb.asm.tree.InsnList();
                int slot = 0;
                for (Type a : Type.getArgumentTypes(mn.desc)) { l.add(new VarInsnNode(a.getOpcode(Opcodes.ILOAD), slot)); slot += a.getSize(); }
                l.add(new MethodInsnNode(Opcodes.INVOKESTATIC, recorder, mn.name, mn.desc, false));
                l.add(new jdk.internal.org.objectweb.asm.tree.InsnNode(Type.getReturnType(mn.desc).getOpcode(Opcodes.IRETURN)));
                mn.instructions = l;
                mn.tryCatchBlocks = new ArrayList<>();
                mn.localVariables = null;
                continue;
            }
            if ((mn.access & Opcodes.ACC_STATIC) == 0 || (mn.access & Opcodes.ACC_PUBLIC) == 0) continue;
            // if (!GLBridge.sync()) return 0;  - the frame at the jump's target is the method's entry frame
            jdk.internal.org.objectweb.asm.tree.InsnList g = new jdk.internal.org.objectweb.asm.tree.InsnList();
            jdk.internal.org.objectweb.asm.tree.LabelNode go = new jdk.internal.org.objectweb.asm.tree.LabelNode();
            g.add(new MethodInsnNode(Opcodes.INVOKESTATIC, "slopcraft/forge/client/GLBridge", "sync", "()Z", false));
            g.add(new jdk.internal.org.objectweb.asm.tree.JumpInsnNode(Opcodes.IFNE, go));
            Type rt = Type.getReturnType(mn.desc);
            switch (rt.getSort()) {
                case Type.VOID: break;
                case Type.LONG: g.add(new jdk.internal.org.objectweb.asm.tree.InsnNode(Opcodes.LCONST_0)); break;
                case Type.FLOAT: g.add(new jdk.internal.org.objectweb.asm.tree.InsnNode(Opcodes.FCONST_0)); break;
                case Type.DOUBLE: g.add(new jdk.internal.org.objectweb.asm.tree.InsnNode(Opcodes.DCONST_0)); break;
                case Type.OBJECT:
                    if (rt.getDescriptor().equals("Ljava/lang/String;")) g.add(new LdcInsnNode(""));
                    else g.add(new jdk.internal.org.objectweb.asm.tree.InsnNode(Opcodes.ACONST_NULL));
                    break;
                case Type.ARRAY: g.add(new jdk.internal.org.objectweb.asm.tree.InsnNode(Opcodes.ACONST_NULL)); break;
                default: g.add(new jdk.internal.org.objectweb.asm.tree.InsnNode(Opcodes.ICONST_0)); break;
            }
            g.add(new jdk.internal.org.objectweb.asm.tree.InsnNode(rt.getOpcode(Opcodes.IRETURN)));
            g.add(go);
            boolean frameAtStart = false;
            for (AbstractInsnNode in = mn.instructions.getFirst(); in != null; in = in.getNext()) {
                if (in instanceof jdk.internal.org.objectweb.asm.tree.FrameNode) { frameAtStart = true; break; }
                if (in.getOpcode() >= 0) break;
            }
            if (!frameAtStart) {
                List<Object> locals = new ArrayList<>();
                for (Type a : Type.getArgumentTypes(mn.desc)) {
                    switch (a.getSort()) {
                        case Type.BOOLEAN: case Type.BYTE: case Type.CHAR: case Type.SHORT: case Type.INT: locals.add(Opcodes.INTEGER); break;
                        case Type.FLOAT: locals.add(Opcodes.FLOAT); break;
                        case Type.LONG: locals.add(Opcodes.LONG); break;
                        case Type.DOUBLE: locals.add(Opcodes.DOUBLE); break;
                        default: locals.add(a.getInternalName()); break;
                    }
                }
                g.add(new jdk.internal.org.objectweb.asm.tree.FrameNode(Opcodes.F_NEW, locals.size(), locals.toArray(), 0, new Object[0]));
            }
            mn.instructions.insert(g);
            mn.maxStack = Math.max(mn.maxStack, 2);
        }
        ClassWriter cw = new ClassWriter(ClassWriter.COMPUTE_MAXS);
        cn.accept(cw);
        Path dst = out.resolve(cn.name + ".class");
        Files.createDirectories(dst.getParent());
        Files.write(dst, cw.toByteArray());
    }
    /* the calls of an unsupported GL class that bind or delete nothing - glUseProgram(0), glBindBuffer(target, 0),
     * glBindFramebuffer(target, 0), glDeleteObjectARB(0)...: with no program, buffer or framebuffer of a mod's own
     * there can be, binding "none" is the state the context is already in and deleting object 0 is nothing, so such
     * a call does nothing rather than throw (JourneyMap unbinds its map filter's program after every tile, whether
     * it made one or not; Prefab cleans up the shader it could not make). Any other call of the class is LWJGL's: it
     * throws, the function having no address. */
    static final java.util.regex.Pattern GL_UNBIND = java.util.regex.Pattern.compile(
        "glUseProgram(ObjectARB)?|glBind(Buffer|Framebuffer|Renderbuffer|VertexArray|Program|ProgramPipeline|Sampler|TransformFeedback)(ARB|EXT|NV|APPLE)?"
        + "|glDelete(ObjectARB|Shader|Program|Buffers|Framebuffers|Renderbuffers|VertexArrays|Queries|ProgramsARB|Samplers|ProgramPipelines)(ARB|EXT|NV|APPLE)?");

    static boolean emitNeutralGl(ClassNode cn, Path out) throws IOException {
        boolean changed = false;
        for (MethodNode mn : cn.methods) {
            if ((mn.access & Opcodes.ACC_STATIC) == 0 || (mn.access & Opcodes.ACC_PUBLIC) == 0 || (mn.access & Opcodes.ACC_NATIVE) != 0) continue;
            if (!GL_UNBIND.matcher(mn.name).matches()) continue;
            Type[] at = Type.getArgumentTypes(mn.desc);
            if (at.length == 0 || at[at.length - 1].getSort() != Type.INT || Type.getReturnType(mn.desc).getSort() != Type.VOID) continue;
            if (mn.name.startsWith("glDelete") && at.length != 1) continue;     // the one-object form: glDeleteBuffers(int)
            int slot = 0;
            for (int i = 0; i < at.length - 1; i++) slot += at[i].getSize();
            // if (name == 0) return;
            jdk.internal.org.objectweb.asm.tree.InsnList g = new jdk.internal.org.objectweb.asm.tree.InsnList();
            jdk.internal.org.objectweb.asm.tree.LabelNode go = new jdk.internal.org.objectweb.asm.tree.LabelNode();
            g.add(new VarInsnNode(Opcodes.ILOAD, slot));
            g.add(new jdk.internal.org.objectweb.asm.tree.JumpInsnNode(Opcodes.IFNE, go));
            g.add(new jdk.internal.org.objectweb.asm.tree.InsnNode(Opcodes.RETURN));
            g.add(go);
            boolean frameAtStart = false;
            for (AbstractInsnNode in = mn.instructions.getFirst(); in != null; in = in.getNext()) {
                if (in instanceof jdk.internal.org.objectweb.asm.tree.FrameNode) { frameAtStart = true; break; }
                if (in.getOpcode() >= 0) break;
            }
            if (!frameAtStart) {
                List<Object> locals = new ArrayList<>();
                for (Type a : at) {
                    switch (a.getSort()) {
                        case Type.BOOLEAN: case Type.BYTE: case Type.CHAR: case Type.SHORT: case Type.INT: locals.add(Opcodes.INTEGER); break;
                        case Type.FLOAT: locals.add(Opcodes.FLOAT); break;
                        case Type.LONG: locals.add(Opcodes.LONG); break;
                        case Type.DOUBLE: locals.add(Opcodes.DOUBLE); break;
                        default: locals.add(a.getInternalName()); break;
                    }
                }
                g.add(new jdk.internal.org.objectweb.asm.tree.FrameNode(Opcodes.F_NEW, locals.size(), locals.toArray(), 0, new Object[0]));
            }
            mn.instructions.insert(g);
            mn.maxStack = Math.max(mn.maxStack, 1);
            changed = true;
        }
        if (!changed) return false;
        ClassWriter cw = new ClassWriter(ClassWriter.COMPUTE_MAXS);
        cn.accept(cw);
        Path dst = out.resolve(cn.name + ".class");
        Files.createDirectories(dst.getParent());
        Files.write(dst, cw.toByteArray());
        return true;
    }

    /* The shader-object calls of GL 2.0 and its ARB extensions: the layer reports neither, but a mod that makes a
     * shader without asking (Prefab, Twilight Forest) gets one that does nothing rather than an exception
     * (slopcraft.forge.client.GLShaders). Their other calls (draw buffers, separate stencil) stay LWJGL's. */
    static final Set<String> SHADER_CLASSES = new HashSet<>(Arrays.asList(
        "org/lwjgl/opengl/GL20", "org/lwjgl/opengl/GL21", "org/lwjgl/opengl/ARBShaderObjects", "org/lwjgl/opengl/ARBVertexShader"));
    static final java.util.regex.Pattern SHADER_CALL = java.util.regex.Pattern.compile(
        "gl(ShaderSource|CreateShader|IsShader|CompileShader|DeleteShader|CreateProgram|IsProgram|AttachShader|AttachObject|DetachShader"
        + "|DetachObject|LinkProgram|UseProgram|ValidateProgram|DeleteProgram|DeleteObject|GetHandle|GetShader|GetProgram|GetObjectParameter"
        + "|GetInfoLog|GetAttached|GetUniform|GetActiveUniform|GetActiveAttrib|GetAttribLocation|BindAttribLocation|Uniform|VertexAttrib"
        + "|EnableVertexAttribArray|DisableVertexAttribArray|GetVertexAttrib).*");

    static void emitShaderObjects(ClassNode cn, Path out) throws IOException {
        final String gs = "slopcraft/forge/client/GLShaders";
        for (MethodNode mn : cn.methods) {
            if ((mn.access & Opcodes.ACC_STATIC) == 0 || (mn.access & Opcodes.ACC_PUBLIC) == 0 || (mn.access & Opcodes.ACC_NATIVE) != 0) continue;
            String nm = mn.name;
            if (!SHADER_CALL.matcher(nm).matches()) continue;
            Type[] at = Type.getArgumentTypes(mn.desc);
            Type rt = Type.getReturnType(mn.desc);
            String d = mn.desc;
            jdk.internal.org.objectweb.asm.tree.InsnList l = new jdk.internal.org.objectweb.asm.tree.InsnList();
            String call = null, callDesc = null;
            int[] args = new int[0];
            if (nm.startsWith("glCreate") && rt.getSort() == Type.INT) { call = "create"; callDesc = "()I"; }
            else if ((nm.startsWith("glDelete")) && d.equals("(I)V")) { call = "delete"; callDesc = "(I)V"; args = new int[] {0}; }
            else if (nm.startsWith("glIs") && d.equals("(I)Z")) { call = "known"; callDesc = "(I)Z"; args = new int[] {0}; }
            else if (nm.startsWith("glUseProgram") && d.equals("(I)V")) { call = "use"; callDesc = "(I)V"; args = new int[] {0}; }
            else if (nm.equals("glGetHandleARB")) { call = "current"; callDesc = "()I"; }
            else if (nm.matches("glGet(Shader|Program|ObjectParameter)(i|f)?(ARB)?") && at.length == 2 && rt.getSort() == Type.INT) {
                call = "param"; callDesc = "(I)I"; args = new int[] {1};
            } else if (nm.matches("glGetObjectParameterfARB") && at.length == 2) { call = "paramf"; callDesc = "(I)F"; args = new int[] {1}; }
            else if (nm.matches("glGet(Shader|Program|ObjectParameter)(ARB)?") && at.length == 3 && d.endsWith("Ljava/nio/IntBuffer;)V")) {
                call = "param"; callDesc = "(ILjava/nio/IntBuffer;)V"; args = new int[] {1, 2};
            } else if (nm.matches("glGet(Shader|Program|ObjectParameter)(ARB)?") && at.length == 3 && d.endsWith("Ljava/nio/FloatBuffer;)V")) {
                call = "param"; callDesc = "(ILjava/nio/FloatBuffer;)V"; args = new int[] {1, 2};
            } else if (rt.getSort() == Type.VOID && at.length == 3 && d.endsWith("Ljava/nio/IntBuffer;Ljava/nio/ByteBuffer;)V")
                       && nm.matches("glGet(ShaderInfoLog|ProgramInfoLog|InfoLogARB|ShaderSource|ShaderSourceARB)")) {
                call = "empty"; callDesc = "(Ljava/nio/IntBuffer;Ljava/nio/ByteBuffer;)V"; args = new int[] {1, 2};
            } else if (nm.startsWith("glGetAttached") && at.length == 3) { call = "none"; callDesc = "(Ljava/nio/IntBuffer;)V"; args = new int[] {1}; }
            else if (nm.matches("glGet(Uniform|Attrib)Location(ARB)?") && at.length == 2) {
                call = "location"; callDesc = "(ILjava/lang/Object;)I"; args = new int[] {0, 1};
            }
            if (call != null) {
                for (int a : args) {
                    int slot = 0;
                    for (int i = 0; i < a; i++) slot += at[i].getSize();
                    l.add(new VarInsnNode(at[a].getOpcode(Opcodes.ILOAD), slot));
                }
                l.add(new MethodInsnNode(Opcodes.INVOKESTATIC, gs, call, callDesc, false));
                Type cr = Type.getReturnType(callDesc);
                if (rt.getSort() == Type.VOID && cr.getSort() != Type.VOID) l.add(new jdk.internal.org.objectweb.asm.tree.InsnNode(cr.getSize() == 2 ? Opcodes.POP2 : Opcodes.POP));
                if (rt.getSort() != Type.VOID && cr.getSort() == Type.VOID) call = null;
            }
            if (call == null || rt.getSort() != Type.getReturnType(callDesc).getSort()) {
                // nothing to answer with: the neutral value (a String is empty: a log, a name, a source)
                if (call != null) l = new jdk.internal.org.objectweb.asm.tree.InsnList();
                switch (rt.getSort()) {
                    case Type.VOID: break;
                    case Type.LONG: l.add(new jdk.internal.org.objectweb.asm.tree.InsnNode(Opcodes.LCONST_0)); break;
                    case Type.FLOAT: l.add(new jdk.internal.org.objectweb.asm.tree.InsnNode(Opcodes.FCONST_0)); break;
                    case Type.DOUBLE: l.add(new jdk.internal.org.objectweb.asm.tree.InsnNode(Opcodes.DCONST_0)); break;
                    case Type.OBJECT:
                        if (rt.getDescriptor().equals("Ljava/lang/String;")) l.add(new LdcInsnNode(""));
                        else l.add(new jdk.internal.org.objectweb.asm.tree.InsnNode(Opcodes.ACONST_NULL));
                        break;
                    case Type.ARRAY: l.add(new jdk.internal.org.objectweb.asm.tree.InsnNode(Opcodes.ACONST_NULL)); break;
                    default: l.add(new jdk.internal.org.objectweb.asm.tree.InsnNode(Opcodes.ICONST_0)); break;
                }
            }
            l.add(new jdk.internal.org.objectweb.asm.tree.InsnNode(rt.getOpcode(Opcodes.IRETURN)));
            mn.instructions = l;
            mn.tryCatchBlocks = new ArrayList<>();
            mn.localVariables = null;
            mn.visibleLocalVariableAnnotations = null;
            mn.invisibleLocalVariableAnnotations = null;
        }
        ClassWriter cw = new ClassWriter(ClassWriter.COMPUTE_MAXS);
        cn.accept(cw);
        Path dst = out.resolve(cn.name + ".class");
        Files.createDirectories(dst.getParent());
        Files.write(dst, cw.toByteArray());
    }

    static final Set<String> LWJGL_REAL = new HashSet<>(Arrays.asList(
        "org/lwjgl/opengl/DisplayMode", "org/lwjgl/opengl/PixelFormat", "org/lwjgl/opengl/OpenGLException",
        "org/lwjgl/opengl/Util", "org/lwjgl/opengl/ContextAttribs", "org/lwjgl/opengl/PixelFormatLWJGL"));

    static void emitLwjglStandIns(Path out, HandWritten hw) throws IOException {
        String jar = null;
        for (String j : libJars) if (j.replace('\\', '/').matches(".*/lwjgl-[^/]*\\.jar")) jar = j;
        if (jar == null) { log("lwjgl: no LWJGL jar among the libraries, no stand-ins"); return; }
        int n = 0, real = 0, neutral = 0, shaders = 0;
        try (ZipFile z = new ZipFile(jar)) {
            for (Enumeration<? extends ZipEntry> en = z.entries(); en.hasMoreElements(); ) {
                String e = en.nextElement().getName();
                if (!e.endsWith(".class") || e.indexOf('$') >= 0) continue;
                String name = e.substring(0, e.length() - 6);
                boolean pkg = name.equals("org/lwjgl/Sys") || name.matches("org/lwjgl/(opengl|input|openal)/[^/]+");
                if (!pkg || LWJGL_REAL.contains(name) || LWJGL_GL_SUPPORT.contains(name)) continue;
                if (overlayDir != null && Files.isRegularFile(Paths.get(overlayDir, name + ".java"))) continue;
                if (handDir != null && Files.isRegularFile(Paths.get(handDir, name + ".java"))) continue;
                if (name.startsWith("org/lwjgl/opengl/")) {
                    ClassNode full = new ClassNode();
                    try (InputStream in = z.getInputStream(z.getEntry(e))) { new ClassReader(in).accept(full, ClassReader.EXPAND_FRAMES); }
                    if (LWJGL_GL_REAL.contains(name)) {
                        emitRealGl(full, out);
                        real++;
                        continue;
                    }
                    if (SHADER_CLASSES.contains(name)) {        // shader objects: made, but with no effect
                        emitShaderObjects(full, out);
                        shaders++;
                        continue;
                    }
                    if (glFunctionClass(full)) {                // GL 1.5 and later, the extensions: LWJGL's, unsupported
                        if (emitNeutralGl(full, out)) neutral++;
                        continue;
                    }
                }
                ClassNode cn = new ClassNode();
                try (InputStream in = z.getInputStream(z.getEntry(e))) { new ClassReader(in).accept(cn, ClassReader.SKIP_DEBUG | ClassReader.SKIP_FRAMES); }
                if ((cn.access & (Opcodes.ACC_INTERFACE | Opcodes.ACC_ANNOTATION)) != 0) continue;
                if (cn.superName != null && (cn.superName.endsWith("Exception") || cn.superName.equals("java/lang/Enum"))) continue;
                ClassNode sc = new ClassNode();
                sc.visit(Opcodes.V1_8, cn.access & ~Opcodes.ACC_ABSTRACT | (cn.access & Opcodes.ACC_ABSTRACT), cn.name, cn.signature, cn.superName,
                         cn.interfaces.toArray(new String[0]));
                for (FieldNode f : cn.fields) {
                    if ((f.access & Opcodes.ACC_SYNTHETIC) != 0) continue;
                    int acc = f.access;
                    if (f.value == null && (acc & Opcodes.ACC_STATIC) != 0) acc &= ~Opcodes.ACC_FINAL;
                    sc.fields.add(new FieldNode(acc, f.name, f.desc, f.signature, f.value));
                }
                boolean noArg = false;
                for (MethodNode mn : cn.methods) {
                    if (mn.name.equals("<clinit>") || (mn.access & Opcodes.ACC_SYNTHETIC) != 0) continue;
                    int acc = mn.access & ~(Opcodes.ACC_NATIVE | Opcodes.ACC_SYNCHRONIZED);
                    MethodNode m2 = new MethodNode(acc, mn.name, mn.desc, mn.signature, mn.exceptions.toArray(new String[0]));
                    if ((acc & Opcodes.ACC_ABSTRACT) == 0) {
                        m2.instructions = standInBody(cn, mn);
                        Type[] args = Type.getArgumentTypes(mn.desc);
                        int locals = (mn.access & Opcodes.ACC_STATIC) != 0 ? 0 : 1;
                        for (Type t : args) locals += t.getSize();
                        m2.maxLocals = locals;
                        m2.maxStack = 4;
                    }
                    if (mn.name.equals("<init>") && mn.desc.equals("()V")) noArg = true;
                    sc.methods.add(m2);
                }
                if (!noArg && (cn.access & Opcodes.ACC_INTERFACE) == 0) {
                    MethodNode c = new MethodNode(Opcodes.ACC_PROTECTED, "<init>", "()V", null, null);
                    c.instructions = standInCtor(cn);
                    c.maxLocals = 1;
                    c.maxStack = 4;
                    sc.methods.add(c);
                }
                ClassWriter cw = new ClassWriter(0);
                sc.accept(cw);
                Path dst = out.resolve(name + ".class");
                Files.createDirectories(dst.getParent());
                Files.write(dst, cw.toByteArray());
                n++;
            }
        }
        log("lwjgl: %d stand-in classes for LWJGL's native half (the window, .input, .openal, Sys); %d GL classes real (GL11 - GL14); "
            + "%d with their unbinding calls neutral; %d with shader objects that do nothing", n, real, neutral, shaders);
    }

    static jdk.internal.org.objectweb.asm.tree.InsnList standInCtor(ClassNode cn) {
        jdk.internal.org.objectweb.asm.tree.InsnList l = new jdk.internal.org.objectweb.asm.tree.InsnList();
        l.add(new VarInsnNode(Opcodes.ALOAD, 0));
        // a stand-in's super class is Object or another stand-in, which has a no-argument constructor
        l.add(new MethodInsnNode(Opcodes.INVOKESPECIAL, cn.superName, "<init>", "()V", false));
        l.add(new jdk.internal.org.objectweb.asm.tree.InsnNode(Opcodes.RETURN));
        return l;
    }

    static jdk.internal.org.objectweb.asm.tree.InsnList standInBody(ClassNode cn, MethodNode mn) {
        if (mn.name.equals("<init>")) return standInCtor(cn);
        jdk.internal.org.objectweb.asm.tree.InsnList l = new jdk.internal.org.objectweb.asm.tree.InsnList();
        String bridge = LWJGL_BRIDGE.get(cn.name + "." + mn.name + mn.desc);
        Type rt = Type.getReturnType(mn.desc);
        if (bridge != null) {
            int dot = bridge.indexOf('.'), par = bridge.indexOf('(');
            l.add(new MethodInsnNode(Opcodes.INVOKESTATIC, bridge.substring(0, dot), bridge.substring(dot + 1, par), bridge.substring(par), false));
            l.add(new jdk.internal.org.objectweb.asm.tree.InsnNode(rt.getOpcode(Opcodes.IRETURN)));
            return l;
        }
        switch (rt.getSort()) {
            case Type.VOID: l.add(new jdk.internal.org.objectweb.asm.tree.InsnNode(Opcodes.RETURN)); break;
            case Type.LONG: l.add(new jdk.internal.org.objectweb.asm.tree.InsnNode(Opcodes.LCONST_0)); l.add(new jdk.internal.org.objectweb.asm.tree.InsnNode(Opcodes.LRETURN)); break;
            case Type.FLOAT: l.add(new jdk.internal.org.objectweb.asm.tree.InsnNode(Opcodes.FCONST_0)); l.add(new jdk.internal.org.objectweb.asm.tree.InsnNode(Opcodes.FRETURN)); break;
            case Type.DOUBLE: l.add(new jdk.internal.org.objectweb.asm.tree.InsnNode(Opcodes.DCONST_0)); l.add(new jdk.internal.org.objectweb.asm.tree.InsnNode(Opcodes.DRETURN)); break;
            case Type.OBJECT: case Type.ARRAY:
                l.add(new jdk.internal.org.objectweb.asm.tree.InsnNode(Opcodes.ACONST_NULL)); l.add(new jdk.internal.org.objectweb.asm.tree.InsnNode(Opcodes.ARETURN)); break;
            default: l.add(new jdk.internal.org.objectweb.asm.tree.InsnNode(Opcodes.ICONST_0)); l.add(new jdk.internal.org.objectweb.asm.tree.InsnNode(Opcodes.IRETURN)); break;
        }
        return l;
    }

    static void stripParameterAnnotations(ClassNode cn) {
        for (MethodNode mn : cn.methods) {
            mn.invisibleParameterAnnotations = null;
            mn.visibleParameterAnnotations = null;
            for (java.lang.reflect.Field f : ANNOTABLE_COUNTS) {
                try { f.setInt(mn, 0); } catch (IllegalAccessException e) { throw new IllegalStateException(e); }
            }
        }
    }

    /* The same for the library jars javac compiles against: a copy of each with the parameter annotations gone.
     * The class path the game runs with keeps the originals. */
    static void sanitizeLibraries(Path outDir) throws IOException {
        Files.createDirectories(outDir);
        for (String j : libJars) {
            Path dst = outDir.resolve(Paths.get(j).getFileName());
            try (ZipInputStream in = new ZipInputStream(new BufferedInputStream(new FileInputStream(j)));
                 ZipOutputStream out = new ZipOutputStream(new BufferedOutputStream(Files.newOutputStream(dst)))) {
                ZipEntry e;
                Set<String> seen = new HashSet<>();
                while ((e = in.getNextEntry()) != null) {
                    if (e.isDirectory() || !seen.add(e.getName())) continue;
                    byte[] b = readAll(in);
                    if (e.getName().endsWith(".class")) {
                        try {
                            ClassNode cn = new ClassNode();
                            new ClassReader(b).accept(cn, 0);
                            stripParameterAnnotations(cn);
                            ClassWriter cw = new ClassWriter(0);
                            cn.accept(cw);
                            b = cw.toByteArray();
                        } catch (RuntimeException ex) { /* leave a class ASM cannot read as it was */ }
                    }
                    out.putNextEntry(new ZipEntry(e.getName()));
                    out.write(b);
                    out.closeEntry();
                }
            }
        }
        log("libraries: %d compile-time copies in %s", libJars.size(), outDir);
    }

    /* The real vanilla code reads its data off the class path: Bootstrap.register loads every recipe from
     * assets/minecraft/recipes and checks every loot table, and Forge's classes read assets/forge. So the run-time
     * class path carries the client jar's and Forge's resources - everything in them that is not a class - as one
     * jar of their own. Like the client jar it comes from, it is built locally and never committed. */
    static void vanillaResources(Path out) throws IOException {
        int n = 0;
        try (ZipOutputStream zo = new ZipOutputStream(new BufferedOutputStream(Files.newOutputStream(out)))) {
            Set<String> seen = new HashSet<>();
            for (String src : new String[] {clientJar, forgeJar}) {
                if (src == null) continue;
                try (ZipInputStream zi = new ZipInputStream(new BufferedInputStream(new FileInputStream(src)))) {
                    ZipEntry e;
                    while ((e = zi.getNextEntry()) != null) {
                        String name = e.getName();
                        if (e.isDirectory() || name.endsWith(".class") || name.startsWith("META-INF/")) continue;
                        if (src == forgeJar && !name.startsWith("assets/")) continue;
                        if (!seen.add(name)) continue;
                        zo.putNextEntry(new ZipEntry(name));
                        zo.write(readAll(zi));
                        zo.closeEntry();
                        n++;
                    }
                }
            }
        }
        log("vanilla resources: %d files in %s", n, out);
    }

    static void die(String s) { System.err.println("shimgen: " + s); System.exit(2); }
    static void log(String f, Object... a) { System.out.println("shimgen: " + String.format(f, a)); }

    static Map<String, byte[]> readJar(String path, java.util.function.Predicate<String> keep) throws IOException {
        Map<String, byte[]> out = new TreeMap<>();
        try (ZipInputStream z = new ZipInputStream(new BufferedInputStream(new FileInputStream(path)))) {
            ZipEntry e;
            while ((e = z.getNextEntry()) != null) {
                if (e.isDirectory() || !keep.test(e.getName())) continue;
                String n = e.getName();
                out.put(n.substring(0, n.length() - (n.endsWith(".class") ? 6 : 0)), readAll(z));
            }
        }
        return out;
    }

    // ------------------------------------------------------------------ mappings (tools/mcp)

    /* notch -> SRG class names, and SRG -> MCP member names. SRG class names in 1.12 are already the
     * deobfuscated ones (net/minecraft/block/Block), so a class needs one step and a member needs two. */
    static Map<String, String> notchClass = new HashMap<>();
    static Map<String, String> notchField = new HashMap<>();   // "owner/name" -> srg
    static Map<String, String> notchMethod = new HashMap<>();  // "owner/name desc" -> srg
    static Map<String, String> srgToMcp = new HashMap<>();      // field_ / func_ -> mcp
    static Map<String, String> srgParam = new HashMap<>();      // p_12345_1_ -> name
    static Map<String, String> srgDoc = new HashMap<>();        // func_/field_ -> javadoc text

    static void loadMappings() throws IOException {
        for (String line : Files.readAllLines(Paths.get(mcpDir, "joined.srg"))) {
            String[] p = line.split(" ");
            switch (p[0]) {
                case "CL:": notchClass.put(p[1], p[2]); break;
                case "FD:": {
                    int s = p[2].lastIndexOf('/');
                    notchField.put(p[1], p[2].substring(s + 1));
                    break;
                }
                case "MD:": {
                    int s = p[3].lastIndexOf('/');
                    notchMethod.put(p[1] + " " + p[2], p[3].substring(s + 1));
                    break;
                }
            }
        }
        for (String f : new String[] {"fields.csv", "methods.csv"}) readCsv(Paths.get(mcpDir, f), true);
        readCsv(Paths.get(mcpDir, "params.csv"), false);
        log("mappings: %d classes, %d fields, %d methods, %d names", notchClass.size(), notchField.size(),
            notchMethod.size(), srgToMcp.size());
    }

    static void readCsv(Path p, boolean members) throws IOException {
        List<String> lines = Files.readAllLines(p);
        for (int i = 1; i < lines.size(); i++) {
            List<String> c = csvSplit(lines.get(i));
            if (c.size() < 2) continue;
            if (members) {
                srgToMcp.put(c.get(0), c.get(1));
                if (c.size() >= 4 && !c.get(3).isEmpty()) srgDoc.put(c.get(0), c.get(3));
            } else srgParam.put(c.get(0), c.get(1));
        }
    }

    static List<String> csvSplit(String s) {
        List<String> out = new ArrayList<>();
        StringBuilder b = new StringBuilder();
        boolean q = false;
        for (int i = 0; i < s.length(); i++) {
            char ch = s.charAt(i);
            if (q) {
                if (ch == '"') { if (i + 1 < s.length() && s.charAt(i + 1) == '"') { b.append('"'); i++; } else q = false; }
                else b.append(ch);
            } else if (ch == '"') q = true;
            else if (ch == ',') { out.add(b.toString()); b.setLength(0); }
            else b.append(ch);
        }
        out.add(b.toString());
        return out;
    }

    static String mcp(String srg) { String n = srgToMcp.get(srg); return n != null ? n : srg; }

    // ------------------------------------------------------------------ Forge's binary patches

    /* ClassPatchManager.readPatch and applyPatch: a header naming the class, an Adler-32 of the clean bytes when
     * the class exists, and a GDiff patch that turns the clean class into the patched one. A patch with
     * exists = false creates a class vanilla does not have. */
    static void applyBinpatches(Map<String, byte[]> notch) throws IOException {
        Map<String, byte[]> patches = readJar(binpatchJar, n -> n.startsWith("binpatch/client/") && n.endsWith(".binpatch"));
        int applied = 0, created = 0, skipped = 0;
        for (byte[] p : patches.values()) {
            DataInputStream in = new DataInputStream(new ByteArrayInputStream(p));
            in.readUTF();                                   // name
            String source = in.readUTF().replace('.', '/');
            String target = in.readUTF().replace('.', '/');
            boolean exists = in.readBoolean();
            int checksum = exists ? in.readInt() : 0;
            byte[] diff = new byte[in.readInt()];
            in.readFully(diff);
            byte[] clean = exists ? notch.get(source) : new byte[0];
            if (clean == null) { skipped++; continue; }
            if (exists) {
                Adler32 a = new Adler32();
                a.update(clean);
                if ((int) a.getValue() != checksum) { skipped++; continue; }
            }
            byte[] patched = gdiff(clean, diff);
            if (!exists) { notch.put(source, patched); created++; notchClass.putIfAbsent(source, target); }
            else { notch.put(source, patched); applied++; }
        }
        log("forge binpatches: %d applied, %d new classes, %d skipped", applied, created, skipped);
    }

    static byte[] gdiff(byte[] src, byte[] patch) throws IOException {
        DataInputStream in = new DataInputStream(new ByteArrayInputStream(patch));
        if (in.readInt() != 0xd1ffd1ff || in.readUnsignedByte() != 4) throw new IOException("not a GDiff patch");
        ByteArrayOutputStream out = new ByteArrayOutputStream(src.length + 4096);
        for (;;) {
            int c = in.readUnsignedByte();
            if (c == 0) break;
            if (c <= 246) { byte[] b = new byte[c]; in.readFully(b); out.write(b); continue; }
            if (c == 247) { byte[] b = new byte[in.readUnsignedShort()]; in.readFully(b); out.write(b); continue; }
            if (c == 248) { byte[] b = new byte[in.readInt()]; in.readFully(b); out.write(b); continue; }
            long off; int len;
            switch (c) {
                case 249: off = in.readUnsignedShort(); len = in.readUnsignedByte(); break;
                case 250: off = in.readUnsignedShort(); len = in.readUnsignedShort(); break;
                case 251: off = in.readUnsignedShort(); len = in.readInt(); break;
                case 252: off = in.readInt() & 0xffffffffL; len = in.readUnsignedByte(); break;
                case 253: off = in.readInt() & 0xffffffffL; len = in.readUnsignedShort(); break;
                case 254: off = in.readInt() & 0xffffffffL; len = in.readInt(); break;
                default: off = in.readLong(); len = in.readInt(); break;
            }
            out.write(src, (int) off, len);
        }
        return out.toByteArray();
    }

    // ------------------------------------------------------------------ remapping

    /* notch -> MCP. Member lookups walk up the notch hierarchy, because a method a class inherits is named in the
     * mapping only on the class that declares it, and an override has to get the same name as what it overrides. */
    static Map<String, ClassNode> notchNodes = new HashMap<>();

    static ClassNode remapNotch(byte[] b) {
        ClassNode raw = new ClassNode();
        new ClassReader(b).accept(raw, ClassReader.SKIP_CODE);
        notchNodes.put(raw.name, raw);
        ClassNode out = new ClassNode();
        new ClassReader(b).accept(new ClassRemapper(out, NOTCH), ClassReader.SKIP_CODE);
        return out;
    }

    /* notch -> MCP (for the generated source and for compiling against) and notch -> SRG (for what runs). The two
     * differ only in the last step of a member's name. */
    static final Remapper NOTCH = new NotchRemapper(true);
    static final Remapper NOTCH_SRG = new NotchRemapper(false);

    static final class NotchRemapper extends Remapper {
        final boolean toMcp;
        NotchRemapper(boolean toMcp) { this.toMcp = toMcp; }
        String last(String srg) { return toMcp ? mcp(srg) : srg; }
        @Override public String map(String name) {
            String m = notchClass.get(name);
            if (m != null) return m;
            int d = name.lastIndexOf('$');
            if (d > 0) {                                 // an inner class the mapping lists only through its outer
                String outer = map(name.substring(0, d));
                if (!outer.equals(name.substring(0, d))) return outer + name.substring(d);
            }
            return name;
        }
        /* A field reference in code names the class it was accessed through, which may be a subclass of the one
         * that declares it - or, for a constant, an interface the class implements. */
        @Override public String mapFieldName(String owner, String name, String desc) {
            Deque<String> todo = new ArrayDeque<>();
            Set<String> seen = new HashSet<>();
            todo.add(owner);
            while (!todo.isEmpty()) {
                String o = todo.poll();
                if (o == null || !seen.add(o)) continue;
                String srg = notchField.get(o + "/" + name);
                if (srg != null) return last(srg);
                ClassNode cn = notchNodes.get(o);
                if (cn == null) continue;
                if (cn.superName != null) todo.add(cn.superName);
                todo.addAll(cn.interfaces);
            }
            return name;
        }
        @Override public String mapMethodName(String owner, String name, String desc) {
            if (name.startsWith("<")) return name;
            for (String o = owner; o != null; o = superOf(o)) {
                String srg = notchMethod.get(o + "/" + name + " " + desc);
                if (srg != null) return last(srg);
                ClassNode cn = notchNodes.get(o);
                if (cn != null) for (String itf : cn.interfaces) {
                    String s2 = findInInterfaces(itf, name, desc);
                    if (s2 != null) return last(s2);
                }
            }
            return name;
        }
        /* A lambda's call site names the method of its functional interface. Forge's own jar left a vanilla
         * interface's notch name there (ForgeChunkManager's IThreadedFileIO.writeNextIO is "a"), which FML's
         * deobfuscation at run time maps; here it is mapped as the interface's method is. */
        @Override public String mapInvokeDynamicMethodName(String name, String desc) {
            Type ret = Type.getReturnType(desc);
            if (ret.getSort() != Type.OBJECT) return name;
            String itf = ret.getInternalName();
            String notch = notchNodes.containsKey(itf) ? itf : notchOf(itf);
            ClassNode cn = notch == null ? null : notchNodes.get(notch);
            if (cn == null) return name;
            for (MethodNode mn : cn.methods) {
                if (!mn.name.equals(name) || (mn.access & Opcodes.ACC_ABSTRACT) == 0) continue;
                String srg = findInInterfaces(notch, name, mn.desc);
                if (srg != null) return last(srg);
            }
            return name;
        }
    }

    /** the notch name of a deobfuscated class name, or null */
    static Map<String, String> notchOfClass;
    static synchronized String notchOf(String deobf) {
        if (notchOfClass == null) {
            notchOfClass = new HashMap<>();
            for (Map.Entry<String, String> e : notchClass.entrySet()) notchOfClass.putIfAbsent(e.getValue(), e.getKey());
        }
        return notchOfClass.get(deobf);
    }

    static String superOf(String notchName) {
        ClassNode cn = notchNodes.get(notchName);
        return cn == null ? null : cn.superName;
    }

    static String findInInterfaces(String itf, String name, String desc) {
        String srg = notchMethod.get(itf + "/" + name + " " + desc);
        if (srg != null) return srg;
        ClassNode cn = notchNodes.get(itf);
        if (cn == null) return null;
        for (String s : cn.interfaces) { String r = findInInterfaces(s, name, desc); if (r != null) return r; }
        return null;
    }

    /* Forge's own classes: class names are already deobfuscated, and the vanilla members they override or name are
     * SRG. So this only renames field_/func_ members. */
    static final Remapper SRG = new Remapper() {
        @Override public String mapFieldName(String owner, String name, String desc) { return name.startsWith("field_") ? mcp(name) : name; }
        @Override public String mapMethodName(String owner, String name, String desc) { return name.startsWith("func_") ? mcp(name) : name; }
    };

    static ClassNode remapSrg(byte[] b) {
        ClassNode out = new ClassNode();
        new ClassReader(b).accept(new ClassRemapper(out, SRG), ClassReader.SKIP_CODE);
        return out;
    }

    /* The SRG names of vanilla methods and fields, kept so a generated stub's parameters can be named from
     * params.csv (p_<srg number>_<index>_). Filled lazily from the reverse of srgToMcp. */
    static Map<String, String> mcpToSrgMethod;

    // ------------------------------------------------------------------ Forge parameter names

    /* Forge's classes carry no parameter names in their bytecode. Its sources do; this records, per class and
     * method name and parameter count, the names the source gives. Overloads with the same arity are told apart by
     * the simple names of their parameter types. */
    static Map<String, List<String[]>> forgeParams = new HashMap<>();   // "pkg/Cls#name/arity" -> [types..., names...]

    static final Pattern METHOD_DECL = Pattern.compile(
        "(?:public|protected|private|static|final|abstract|synchronized|native|default|\\s)+" +
        "(?:<[^>]*>\\s*)?[\\w.<>\\[\\],?\\s]+?\\s+(\\w+)\\s*\\(([^)]*)\\)");

    static void loadForgeParamNames() throws IOException {
        Map<String, byte[]> src = readJar(forgeSrcJar, n -> n.endsWith(".java"));
        for (Map.Entry<String, byte[]> e : src.entrySet()) {
            String cls = e.getKey().replaceAll("\\.java$", "");
            String text = new String(e.getValue(), StandardCharsets.UTF_8);
            Matcher mm = METHOD_DECL.matcher(text);
            while (mm.find()) {
                String params = mm.group(2).trim();
                List<String> types = new ArrayList<>(), names = new ArrayList<>();
                if (!params.isEmpty()) {
                    for (String p : splitParams(params)) {
                        p = p.replaceAll("@\\w+(\\([^)]*\\))?", "").replace("final ", "").trim();
                        int sp = p.lastIndexOf(' ');
                        if (sp < 0) continue;
                        types.add(simpleTypeName(p.substring(0, sp).trim()));
                        names.add(p.substring(sp + 1).trim());
                    }
                }
                String key = cls + "#" + mm.group(1) + "/" + names.size();
                String[] rec = new String[names.size() * 2];
                for (int i = 0; i < names.size(); i++) { rec[i] = types.get(i); rec[names.size() + i] = names.get(i); }
                forgeParams.computeIfAbsent(key, k -> new ArrayList<>()).add(rec);
            }
        }
        log("forge sources: parameter names for %d method keys", forgeParams.size());
    }

    static List<String> splitParams(String s) {
        List<String> out = new ArrayList<>();
        int depth = 0, start = 0;
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            if (c == '<') depth++;
            else if (c == '>') depth--;
            else if (c == ',' && depth == 0) { out.add(s.substring(start, i)); start = i + 1; }
        }
        out.add(s.substring(start));
        return out;
    }

    static String simpleTypeName(String t) {
        t = t.replaceAll("<.*>", "").replace("...", "[]").trim();
        int d = t.lastIndexOf('.');
        return d >= 0 ? t.substring(d + 1) : t;
    }

    // ------------------------------------------------------------------ third-party libraries

    /* Types in the real library jars (guava, gson, netty, log4j, lwjgl, authlib, ...). The shim is compiled and
     * run against those jars rather than reimplementing them, so a signature may name any of their types; a type
     * that is in neither the surface, the JDK nor a library gets an empty placeholder so the signature compiles. */
    static Set<String> libraryTypes = new HashSet<>();

    static void loadLibraryIndex() throws IOException {
        for (String j : libJars) {
            try (ZipFile z = new ZipFile(j)) {
                Enumeration<? extends ZipEntry> en = z.entries();
                while (en.hasMoreElements()) {
                    String n = en.nextElement().getName();
                    if (n.endsWith(".class")) libraryTypes.add(n.substring(0, n.length() - 6));
                }
            }
        }
        log("libraries: %d jars, %d types", libJars.size(), libraryTypes.size());
    }

    // ------------------------------------------------------------------ the model

    /* Every class in the surface, with its nesting resolved and its members filtered to what a mod can see. */
    static class Model {
        final Map<String, ClassNode> classes;
        final Map<String, List<String>> nested = new HashMap<>();   // outer -> inner internal names
        final Map<String, String> outerOf = new HashMap<>();
        final Map<String, String> simpleName = new HashMap<>();
        final Map<String, Integer> innerAccess = new HashMap<>();
        final Set<String> anonymous = new HashSet<>();
        final Set<String> placeholders = new TreeSet<>();
        final Set<String> interfaceUse = new HashSet<>();     // types named in an implements clause

        Model(Map<String, ClassNode> c) { classes = c; }

        void build() {
            for (ClassNode cn : classes.values()) {
                for (InnerClassNode ic : cn.innerClasses) {
                    if (!classes.containsKey(ic.name)) continue;
                    if (ic.outerName == null || ic.innerName == null) { anonymous.add(ic.name); continue; }
                    if (!ic.name.equals(ic.outerName + "$" + ic.innerName)) continue;
                    if (outerOf.containsKey(ic.name)) continue;
                    outerOf.put(ic.name, ic.outerName);
                    simpleName.put(ic.name, ic.innerName);
                    innerAccess.put(ic.name, ic.access);
                    nested.computeIfAbsent(ic.outerName, k -> new ArrayList<>()).add(ic.name);
                }
            }
            for (List<String> l : nested.values()) Collections.sort(l);
            // anything with a $ that is not a recognised member class is local or anonymous: not API
            for (String n : classes.keySet()) {
                if (n.indexOf('$') > 0 && !outerOf.containsKey(n)) anonymous.add(n);
            }
        }

        /* Access as a mod sees it at run time, which is not what the bytecode says:
         *  - Forge's access transformer (forge_at.cfg) widens some 340 vanilla members and classes before any mod
         *    loads, and mods are written against the widened access (Block.setHardness is public to a mod);
         *  - a class nobody outside its package could name is still named by public signatures elsewhere
         *    (EnumHelper names StructureStrongholdPieces.Stronghold), so every non-private type is made public -
         *    wider than vanilla, never narrower, which costs a mod nothing;
         *  - an override may not narrow access or add checked exceptions, and after the widening above some
         *    vanilla overrides would, so each is raised to what it overrides and its throws trimmed to match. */
        /* Mojang's obfuscator kept the generic signatures of some classes and dropped others: RegistryNamespaced
         * still says it implements IObjectIntIterable<V>, but IObjectIntIterable itself has no type parameter left.
         * Every type is therefore given as many type parameters as the most any signature anywhere passes it, so
         * that the surviving generic signatures compile. */
        final Map<String, Integer> genericArity = new HashMap<>();

        void countGenerics() {
            for (ClassNode cn : classes.values()) {
                if (cn.signature != null) new SignatureReader(cn.signature).accept(new ArityCounter());
                for (FieldNode f : cn.fields) if (f.signature != null) new SignatureReader(f.signature).acceptType(new ArityCounter());
                for (MethodNode mn : cn.methods) if (mn.signature != null) new SignatureReader(mn.signature).accept(new ArityCounter());
            }
        }

        class ArityCounter extends SignatureVisitor {
            final Deque<String> names = new ArrayDeque<>();
            final Deque<int[]> counts = new ArrayDeque<>();
            ArityCounter() { super(ASM_API); }
            @Override public void visitClassType(String name) { names.push(name); counts.push(new int[1]); }
            @Override public void visitInnerClassType(String name) {
                String outer = names.isEmpty() ? "" : names.pop();
                int[] c = counts.isEmpty() ? new int[1] : counts.pop();
                record(outer, c[0]);
                names.push(outer + "$" + name);
                counts.push(new int[1]);
            }
            @Override public void visitTypeArgument() { if (!counts.isEmpty()) counts.peek()[0]++; }
            @Override public SignatureVisitor visitTypeArgument(char w) { if (!counts.isEmpty()) counts.peek()[0]++; return this; }
            @Override public void visitEnd() { if (!names.isEmpty()) record(names.pop(), counts.pop()[0]); }
            void record(String n, int c) { if (c > 0) genericArity.merge(n, c, Math::max); }
        }

        void normalize() throws IOException {
            countGenerics();
            if (forgeJar != null) applyAccessTransformer();
            for (ClassNode cn : classes.values()) {
                if ((cn.access & Opcodes.ACC_PRIVATE) == 0) cn.access = (cn.access & ~Opcodes.ACC_PROTECTED) | Opcodes.ACC_PUBLIC;
                Integer ia = innerAccess.get(cn.name);
                if (ia != null && (ia & Opcodes.ACC_PRIVATE) == 0)
                    innerAccess.put(cn.name, (ia & ~Opcodes.ACC_PROTECTED) | Opcodes.ACC_PUBLIC);
            }
            // two passes, so a widening several levels up reaches the leaves
            for (int pass = 0; pass < 3; pass++)
                for (ClassNode cn : classes.values())
                    for (MethodNode mn : cn.methods) {
                        if (mn.name.startsWith("<") || (mn.access & (Opcodes.ACC_STATIC | Opcodes.ACC_PRIVATE)) != 0) continue;
                        MethodNode over = findOverridden(cn, mn.name, mn.desc);
                        if (over == null) continue;
                        if (rank(mn.access) < rank(over.access))
                            mn.access = (mn.access & ~(Opcodes.ACC_PUBLIC | Opcodes.ACC_PROTECTED)) | (over.access & (Opcodes.ACC_PUBLIC | Opcodes.ACC_PROTECTED));
                        if (mn.exceptions != null && !mn.exceptions.isEmpty()) {
                            List<String> allowed = over.exceptions == null ? Collections.emptyList() : over.exceptions;
                            mn.exceptions.removeIf(e -> !allowed.contains(e) && !isUnchecked(e));
                        }
                    }
        }

        static int rank(int acc) {
            if ((acc & Opcodes.ACC_PUBLIC) != 0) return 3;
            if ((acc & Opcodes.ACC_PROTECTED) != 0) return 2;
            if ((acc & Opcodes.ACC_PRIVATE) != 0) return 0;
            return 1;
        }

        boolean isUnchecked(String internal) {
            for (String c = internal; c != null; ) {
                if (c.equals("java/lang/RuntimeException") || c.equals("java/lang/Error")) return true;
                ClassNode cn = classes.get(c);
                if (cn != null) { c = cn.superName; continue; }
                try {
                    Class<?> k = Class.forName(c.replace('/', '.'), false, jdkLoader());
                    return RuntimeException.class.isAssignableFrom(k) || Error.class.isAssignableFrom(k);
                } catch (Throwable t) { return false; }
            }
            return false;
        }

        MethodNode findOverridden(ClassNode cn, String name, String desc) {
            Deque<String> todo = new ArrayDeque<>();
            if (cn.superName != null) todo.add(cn.superName);
            todo.addAll(cn.interfaces);
            Set<String> seen = new HashSet<>();
            while (!todo.isEmpty()) {
                String n = todo.poll();
                if (!seen.add(n)) continue;
                ClassNode s = classes.get(n);
                if (s == null) continue;
                for (MethodNode mn : s.methods)
                    if (mn.name.equals(name) && sameArgs(mn.desc, desc) && (mn.access & (Opcodes.ACC_PRIVATE | Opcodes.ACC_STATIC)) == 0)
                        return mn;
                if (s.superName != null) todo.add(s.superName);
                todo.addAll(s.interfaces);
            }
            return null;
        }

        static boolean sameArgs(String a, String b) { return a.substring(0, a.indexOf(')')).equals(b.substring(0, b.indexOf(')'))); }

        /* The abstract methods a concrete class inherits and nothing in its hierarchy implements. Only surface
         * classes are consulted; a library supertype is assumed to be satisfied, as it is in vanilla. */
        List<MethodNode> missingAbstract(ClassNode cn) {
            Map<String, MethodNode> abstracts = new LinkedHashMap<>();
            Set<String> implemented = new HashSet<>();
            Deque<String> todo = new ArrayDeque<>();
            Set<String> seen = new HashSet<>();
            todo.add(cn.name);
            // classes first, so a concrete method anywhere up the class chain counts as the implementation
            for (String c = cn.name; c != null; ) {
                ClassNode k = classes.get(c);
                if (k == null) break;
                for (MethodNode mn : k.methods)
                    if (!mn.name.startsWith("<") && (mn.access & (Opcodes.ACC_ABSTRACT | Opcodes.ACC_STATIC)) == 0)
                        implemented.add(mn.name + mn.desc.substring(0, mn.desc.indexOf(')')));
                c = k.superName;
            }
            while (!todo.isEmpty()) {
                String n = todo.poll();
                if (!seen.add(n)) continue;
                ClassNode k = classes.get(n);
                if (k == null) continue;
                for (MethodNode mn : k.methods) {
                    if (mn.name.startsWith("<") || (mn.access & Opcodes.ACC_STATIC) != 0) continue;
                    String key = mn.name + mn.desc.substring(0, mn.desc.indexOf(')'));
                    if ((mn.access & Opcodes.ACC_ABSTRACT) != 0) { if (!n.equals(cn.name)) abstracts.putIfAbsent(key, mn); }
                    else if ((k.access & Opcodes.ACC_INTERFACE) != 0) implemented.add(key);   // a default method
                }
                if (k.superName != null) todo.add(k.superName);
                todo.addAll(k.interfaces);
            }
            List<MethodNode> out = new ArrayList<>();
            for (Map.Entry<String, MethodNode> e : abstracts.entrySet())
                if (!implemented.contains(e.getKey())) {
                    MethodNode copy = new MethodNode(e.getValue().access & ~Opcodes.ACC_ABSTRACT, e.getValue().name,
                        e.getValue().desc, e.getValue().signature, e.getValue().exceptions == null ? null : e.getValue().exceptions.toArray(new String[0]));
                    copy.access = (copy.access & ~(Opcodes.ACC_PRIVATE)) | Opcodes.ACC_PUBLIC;
                    out.add(copy);
                }
            return out;
        }

        /* forge_at.cfg: "<access>[-f|+f] <class> [<member>[<descriptor>]]" in SRG names, * for every member. */
        void applyAccessTransformer() throws IOException {
            byte[] cfg = readJar(forgeJar, n -> n.equals("forge_at.cfg")).get("forge_at.cfg");
            if (cfg == null) return;
            int n = 0;
            for (String line : new String(cfg, StandardCharsets.UTF_8).split("\n")) {
                int hash = line.indexOf('#');
                if (hash >= 0) line = line.substring(0, hash);
                line = line.trim();
                if (line.isEmpty()) continue;
                String[] p = line.split("\\s+");
                if (p.length < 2) continue;
                String acc = p[0];
                boolean unfinal = acc.endsWith("-f"), makefinal = acc.endsWith("+f");
                if (unfinal || makefinal) acc = acc.substring(0, acc.length() - 2);
                String cls = p[1].replace('.', '/');
                ClassNode cn = classes.get(cls);
                if (cn == null) continue;
                n++;
                if (p.length == 2) { cn.access = widen(cn.access, acc, unfinal); continue; }
                String member = p[2];
                int paren = member.indexOf('(');
                if (paren < 0) {                                   // a field, or * for all of them
                    String fname = member.equals("*") ? null : mcp(member);
                    for (FieldNode f : cn.fields) if (fname == null || f.name.equals(fname)) f.access = widen(f.access, acc, unfinal);
                } else {
                    String mname = member.substring(0, paren);
                    String desc = member.substring(paren).replace('.', '/');
                    boolean all = mname.equals("*");
                    String target = mname.equals("<init>") ? "<init>" : mcp(mname);
                    for (MethodNode mn : cn.methods)
                        if (all || (mn.name.equals(target) && (desc.equals("()") || mn.desc.equals(desc))))
                            mn.access = widen(mn.access, acc, unfinal);
                }
            }
            log("forge access transformer: %d lines applied", n);
        }

        static int widen(int access, String to, boolean unfinal) {
            int want = to.equals("public") ? Opcodes.ACC_PUBLIC : to.equals("protected") ? Opcodes.ACC_PROTECTED
                     : to.equals("private") ? Opcodes.ACC_PRIVATE : 0;
            if (rank(want) > rank(access)) access = (access & ~(Opcodes.ACC_PUBLIC | Opcodes.ACC_PROTECTED | Opcodes.ACC_PRIVATE)) | want;
            if (unfinal) access &= ~Opcodes.ACC_FINAL;
            return access;
        }

        /* How many type parameters a type declares: from its signature, from Model.countGenerics when the signature
         * was stripped, or from the class itself for a JDK or library type. */
        int arityOf(String internal) {
            ClassNode cn = classes.get(internal);
            if (cn != null) {
                if (cn.signature != null) {
                    int[] n = new int[1];
                    new SignatureReader(cn.signature).accept(new SignatureVisitor(ASM_API) {
                        @Override public void visitFormalTypeParameter(String name) { n[0]++; }
                    });
                    return n[0];
                }
                return genericArity.getOrDefault(internal, 0);
            }
            try { return Class.forName(internal.replace('/', '.'), false, Emitter.libLoader()).getTypeParameters().length; }
            catch (Throwable t) { return 0; }
        }

        boolean isTopLevel(String n) { return !outerOf.containsKey(n) && !anonymous.contains(n); }

        boolean known(String internal) {
            return classes.containsKey(internal) && !anonymous.contains(internal);
        }

        /* the source spelling of a type: fully qualified, nested classes with dots */
        String javaName(String internal) {
            if (outerOf.containsKey(internal)) return javaName(outerOf.get(internal)) + "." + simpleName.get(internal);
            return internal.replace('/', '.').replace('$', '.');
        }

        /* Would the source compile if it named this type? JDK types always; the surface when the class is kept;
         * library types; anything else becomes a placeholder. */
        void need(String internal) {
            if (internal.startsWith("java/") || internal.startsWith("javax/") && jdkHas(internal)) return;
            if (known(internal) || libraryTypes.contains(internal)) return;
            if (anonymous.contains(internal)) return;
            if (jdkHas(internal)) return;
            placeholders.add(internal);
        }

        static final Map<String, Boolean> JDK = new HashMap<>();
        static boolean jdkHas(String internal) {
            return JDK.computeIfAbsent(internal, n -> {
                try { Class.forName(n.replace('/', '.'), false, jdkLoader()); return true; }
                catch (Throwable t) { return false; }
            });
        }
    }

    // ------------------------------------------------------------------ the hand-written shim

    /* What java/src already declares, found by parsing it (not compiling it: most of it cannot compile until the
     * generated classes exist). A hand-written class keeps every member it has and gets the rest injected. */
    static class HandWritten {
        final Map<String, Path> files = new HashMap<>();                 // top-level internal name -> file
        final Map<String, Set<String>> methods = new HashMap<>();         // internal class -> "name(erased,params)"
        final Map<String, Set<String>> fields = new HashMap<>();
        final Map<String, Set<String>> nestedTypes = new HashMap<>();     // internal class -> simple names declared
        final Map<String, Integer> bodyEnd = new HashMap<>();             // internal class -> offset of closing brace
        final Map<String, Path> fileOf = new HashMap<>();                 // any internal class (incl. nested) -> file
        final Set<String> abstractTypes = new HashSet<>();                // abstract classes and interfaces
        final Set<String> ctorTypes = new HashSet<>();                    // classes that declare a constructor
        final Set<String> blankFinals = new HashSet<>();                  // ... and have blank final fields
        final Map<String, String> superOf = new HashMap<>();              // the superclass the source names
        final Map<String, String> returnTypes = new HashMap<>();          // "internal#name(params)" -> return type
        final Set<String> staticMethods = new HashSet<>();                // "internal#name(params)" declared static
        final Set<String> abstractMethods = new HashSet<>();              // "internal#name(params)" with no body

        /* The hand-written constructors of a class, as lists of parameter types (dotted, erased). */
        List<List<String>> ctors(String internal) {
            List<List<String>> out = new ArrayList<>();
            String simple = internal.substring(Math.max(internal.lastIndexOf('/'), internal.lastIndexOf('$')) + 1);
            for (String k : methods.getOrDefault(internal, Collections.emptySet())) {
                if (!k.startsWith(simple + "(")) continue;
                String inner = k.substring(simple.length() + 1, k.length() - 1);
                out.add(inner.isEmpty() ? new ArrayList<>() : Arrays.asList(inner.split(",")));
            }
            return out;
        }

        static HandWritten scan(Path root, Model m) throws IOException {
            HandWritten h = new HandWritten();
            // java/full overrides java/src file for file: the few classes that are written differently when the
            // shim is built against the real libraries (the logger, which wraps real log4j rather than being it)
            Map<String, Path> byRel = new TreeMap<>();
            try (java.util.stream.Stream<Path> s = Files.walk(root)) {
                s.filter(p -> p.toString().endsWith(".java")).forEach(p -> byRel.put(root.relativize(p).toString().replace('\\', '/'), p));
            }
            if (overlayDir != null && Files.isDirectory(Paths.get(overlayDir))) {
                Path ov = Paths.get(overlayDir);
                try (java.util.stream.Stream<Path> s = Files.walk(ov)) {
                    s.filter(p -> p.toString().endsWith(".java")).forEach(p -> byRel.put(ov.relativize(p).toString().replace('\\', '/'), p));
                }
            }
            List<Path> srcs = new ArrayList<>(byRel.values());
            JavaCompiler jc = ToolProvider.getSystemJavaCompiler();
            StandardJavaFileManager fm = jc.getStandardFileManager(null, null, StandardCharsets.UTF_8);
            List<File> srcFiles = new ArrayList<>();       /* getJavaFileObjectsFromPaths is Java 9 */
            for (Path p : srcs) srcFiles.add(p.toFile());
            JavacTask task = (JavacTask) jc.getTask(null, fm, d -> {}, Arrays.asList("-proc:none"), null,
                                                    fm.getJavaFileObjectsFromFiles(srcFiles));
            Iterable<? extends CompilationUnitTree> units = task.parse();
            SourcePositions pos = Trees.instance(task).getSourcePositions();
            for (CompilationUnitTree cu : units) {
                String pkg = cu.getPackageName() == null ? "" : cu.getPackageName().toString().replace('.', '/');
                Map<String, String> imports = new HashMap<>();
                List<String> wild = new ArrayList<>();
                for (ImportTree it : cu.getImports()) {
                    if (it.isStatic()) continue;
                    String q = it.getQualifiedIdentifier().toString();
                    if (q.endsWith(".*")) wild.add(q.substring(0, q.length() - 2).replace('.', '/'));
                    else imports.put(q.substring(q.lastIndexOf('.') + 1), q.replace('.', '/'));
                }
                Path file = Paths.get(cu.getSourceFile().toUri());
                for (Tree t : cu.getTypeDecls()) {
                    if (!(t instanceof ClassTree)) continue;
                    ClassTree ct = (ClassTree) t;
                    String internal = (pkg.isEmpty() ? "" : pkg + "/") + ct.getSimpleName();
                    h.files.put(internal, file);
                    h.walk(ct, internal, pkg, imports, wild, m, cu, pos, file);
                }
            }
            log("hand-written: %d top-level classes", h.files.size());
            return h;
        }

        void walk(ClassTree ct, String internal, String pkg, Map<String, String> imports, List<String> wild, Model m,
                  CompilationUnitTree cu, SourcePositions pos, Path file) {
            fileOf.put(internal, file);
            if (ct.getModifiers().getFlags().contains(javax.lang.model.element.Modifier.ABSTRACT)
                || ct.getKind() == Tree.Kind.INTERFACE || ct.getKind() == Tree.Kind.ANNOTATION_TYPE)
                abstractTypes.add(internal);
            if (ct.getExtendsClause() != null && ct.getKind() == Tree.Kind.CLASS) {
                String sup = ct.getExtendsClause().toString().replaceAll("<.*", "").trim();
                superOf.put(internal, resolve(sup, pkg, imports, wild, m, internal));
            }
            // blank final instance fields: a constructor that does not assign them does not compile, so vanilla's
            // constructors cannot be added to a class that has them (it must declare the ones mods call itself)
            for (Tree mem : ct.getMembers())
                if (mem instanceof VariableTree) {
                    VariableTree v = (VariableTree) mem;
                    Set<javax.lang.model.element.Modifier> f = v.getModifiers().getFlags();
                    if (f.contains(javax.lang.model.element.Modifier.FINAL) && !f.contains(javax.lang.model.element.Modifier.STATIC)
                        && v.getInitializer() == null) blankFinals.add(internal);
                }
            Set<String> ms = methods.computeIfAbsent(internal, k -> new HashSet<>());
            // (returnTypes: what each hand-written method returns, to hold against vanilla's descriptor)
            Set<String> fs = fields.computeIfAbsent(internal, k -> new HashSet<>());
            Set<String> ns = nestedTypes.computeIfAbsent(internal, k -> new HashSet<>());
            // a type variable erases to its first bound, as javac erases it - which is what the descriptor the
            // generator compares against says (T extends Comparable<T> is Comparable, not Object)
            Map<String, String> tvars = new HashMap<>();
            ct.getTypeParameters().forEach(tp -> tvars.put(tp.getName().toString(),
                tp.getBounds().isEmpty() ? "java.lang.Object" : tp.getBounds().get(0).toString()));
            bodyEnd.put(internal, (int) pos.getEndPosition(cu, ct) - 1);
            for (Tree mem : ct.getMembers()) {
                if (mem instanceof MethodTree) {
                    MethodTree mt = (MethodTree) mem;
                    Map<String, String> mvars = new HashMap<>(tvars);
                    mt.getTypeParameters().forEach(tp -> mvars.put(tp.getName().toString(),
                        tp.getBounds().isEmpty() ? "java.lang.Object" : tp.getBounds().get(0).toString()));
                    StringBuilder sig = new StringBuilder();
                    String name = mt.getName().toString();
                    if (name.equals("<init>")) { name = ct.getSimpleName().toString(); ctorTypes.add(internal); }   // javac's name for a constructor
                    sig.append(name).append('(');
                    boolean first = true;
                    for (VariableTree p : mt.getParameters()) {
                        if (!first) sig.append(',');
                        first = false;
                        sig.append(erase(p.getType().toString(), pkg, imports, wild, mvars, m, internal));
                    }
                    sig.append(')');
                    ms.add(sig.toString());
                    if (mt.getBody() == null) abstractMethods.add(internal + "#" + sig);
                    if (mt.getReturnType() != null)
                        returnTypes.put(internal + "#" + sig, erase(mt.getReturnType().toString(), pkg, imports, wild, mvars, m, internal));
                    if (mt.getModifiers().getFlags().contains(javax.lang.model.element.Modifier.STATIC)) staticMethods.add(internal + "#" + sig);
                } else if (mem instanceof VariableTree) {
                    VariableTree vt = (VariableTree) mem;
                    String fname = vt.getName().toString();
                    fs.add(fname);
                    // mods are compiled against vanilla's access as Forge's access transformer leaves it: a field
                    // public there and narrower here is an IllegalAccessError in the mod (GuiScreen.mc, read by
                    // IndustrialCraft's GUI components)
                    ClassNode real = m.classes.get(internal);
                    if (real != null && !vt.getModifiers().getFlags().contains(javax.lang.model.element.Modifier.PUBLIC))
                        for (FieldNode f : real.fields)
                            if (f.name.equals(fname) && (f.access & Opcodes.ACC_PUBLIC) != 0)
                                log("WARNING: hand-written %s.%s is not public; vanilla's is (with Forge's access transformer)", internal, fname);
                } else if (mem instanceof ClassTree) {
                    ClassTree inner = (ClassTree) mem;
                    ns.add(inner.getSimpleName().toString());
                    walk(inner, internal + "$" + inner.getSimpleName(), pkg, imports, wild, m, cu, pos, file);
                }
            }
        }

        /* A parameter type as written, erased and resolved to a fully qualified name in dotted form. */
        static String erase(String t, String pkg, Map<String, String> imports, List<String> wild, Map<String, String> tvars,
                            Model m, String owner) {
            t = t.replaceAll("@[\\w.]+(\\([^)]*\\))?\\s*", "").trim();
            int dims = 0;
            if (t.endsWith("...")) { dims++; t = t.substring(0, t.length() - 3).trim(); }
            // strip generic arguments, respecting nesting
            StringBuilder b = new StringBuilder();
            int depth = 0;
            for (char c : t.toCharArray()) {
                if (c == '<') depth++;
                else if (c == '>') depth--;
                else if (depth == 0) b.append(c);
            }
            t = b.toString().trim();
            while (t.endsWith("[]")) { dims++; t = t.substring(0, t.length() - 2).trim(); }
            String r;
            switch (t) {
                case "boolean": case "byte": case "char": case "short": case "int": case "long": case "float":
                case "double": case "void": r = t; break;
                default:
                    if (tvars.containsKey(t)) {
                        String bound = tvars.get(t);
                        if (bound.equals(t) || bound.equals("java.lang.Object")) { r = "java.lang.Object"; break; }
                        Map<String, String> rest = new HashMap<>(tvars);
                        rest.remove(t);                        // T extends Comparable<T>: no infinite regress
                        r = erase(bound, pkg, imports, wild, rest, m, owner);
                        break;
                    }
                    r = resolve(t, pkg, imports, wild, m, owner).replace('/', '.').replace('$', '.');
            }
            StringBuilder s = new StringBuilder(r);
            for (int i = 0; i < dims; i++) s.append("[]");
            return s.toString();
        }

        static String resolve(String t, String pkg, Map<String, String> imports, List<String> wild, Model m, String owner) {
            if (t.contains(".")) {                        // qualified: either a package path or Outer.Inner
                String head = t.substring(0, t.indexOf('.'));
                String rest = t.substring(t.indexOf('.') + 1).replace('.', '$');
                if (imports.containsKey(head)) return imports.get(head) + "$" + rest;
                String inPkg = (pkg.isEmpty() ? "" : pkg + "/") + head;
                if (m.classes.containsKey(inPkg)) return inPkg + "$" + rest;
                for (String w : wild) if (m.classes.containsKey(w + "/" + head)) return w + "/" + head + "$" + rest;
                return t.replace('.', '/');
            }
            if (imports.containsKey(t)) return imports.get(t);
            // a nested type of the class itself, or of one of its outers
            for (String o = owner; o != null; o = o.lastIndexOf('$') > 0 ? o.substring(0, o.lastIndexOf('$')) : null) {
                if (m.classes.containsKey(o + "$" + t)) return o + "$" + t;
            }
            String inPkg = (pkg.isEmpty() ? "" : pkg + "/") + t;
            if (m.classes.containsKey(inPkg)) return inPkg;
            for (String w : wild) if (m.classes.containsKey(w + "/" + t) || libraryTypes.contains(w + "/" + t) || Model.jdkHas(w + "/" + t)) return w + "/" + t;
            if (Model.jdkHas("java/lang/" + t)) return "java/lang/" + t;
            return inPkg;                                  // a hand-written class of this package the surface lacks
        }

        boolean hasClass(String internal) { return fileOf.containsKey(internal); }

        /* True when a hand-written superclass of this one - one the build uses - declares the method with a body.
         * Vanilla's override of it is then not generated: a stub there would hide the wiring the hand-written
         * ancestor does (Entity.attackEntityFrom reaching the engine, FMLEvent.applyModContainer keeping the
         * container), and the real override's own code is not available in an engine-owned class anyway. */
        boolean inheritsConcrete(String internal, String key, Model m) {
            Set<String> seen = new HashSet<>();
            for (String c = superOfModel(internal, m); c != null && seen.add(c); c = superOfModel(c, m)) {
                if (!hasClass(c) || !useHandWritten(c, m)) continue;
                if (methods.getOrDefault(c, Collections.emptySet()).contains(key)) return !abstractMethods.contains(c + "#" + key);
            }
            return false;
        }

        String superOfModel(String internal, Model m) {
            ClassNode cn = m.classes.get(internal);
            if (cn != null) return cn.superName;
            return superOf.get(internal);
        }
    }

    // ------------------------------------------------------------------ emission

    static class Emitter {
        final Model m;
        final HandWritten hw;
        int stubId;
        final List<String> stubNames = new ArrayList<>();
        final List<String> silentNames = new ArrayList<>();
        final List<String> generatedMembers = new ArrayList<>();
        // coverage counters
        int classesTotal, classesHand, classesGen;
        int membersTotal, membersHand, membersGen;

        Emitter(Model m, HandWritten hw) { this.m = m; this.hw = hw; }

        void emitAll(Path out) throws IOException {
            Files.createDirectories(out);
            // hand-written files that the surface does not know (slopcraft.forge.*, the library shims) are copied
            // through unchanged: they are the layer itself, not part of the API
            for (Map.Entry<String, Path> e : hw.files.entrySet()) {
                if (m.classes.containsKey(e.getKey())) continue;
                // the layer classes that exist only to stand in for real vanilla ones (the engine-backed Block
                // wrappers and their states): with the real bytecode there is nothing for them to stand in for
                if (hybrid && HYBRID_DROP.contains(e.getKey())) continue;
                // java/src's small copies of guava, gson, log4j, netty and commons exist for a build with no
                // libraries; with the real jars on the class path they would shadow the real thing. That goes for
                // the helpers written into those packages too (io.netty.buffer.SCHeapByteBuf).
                // ... except LWJGL's GL and input classes: with no OpenGL context or window in the JVM the real ones
                // throw, so the layer's stand-ins (java/tools/gen_gl11.py, gen_lwjgl_input.py) are meant to shadow them
                if (libraryTypes.contains(e.getKey()) && !e.getKey().startsWith("org/lwjgl/opengl/")
                    && !e.getKey().startsWith("org/lwjgl/input/")) continue;
                if (e.getKey().startsWith("io/netty/") || e.getKey().startsWith("com/google/common/")
                    || e.getKey().startsWith("com/google/gson/") || e.getKey().startsWith("org/apache/logging/")
                    || e.getKey().startsWith("org/apache/commons/")) continue;
                Path dst = out.resolve(e.getKey() + ".java");
                Files.createDirectories(dst.getParent());
                Files.copy(e.getValue(), dst, StandardCopyOption.REPLACE_EXISTING);
            }
            for (ClassNode cn : m.classes.values()) {
                if (!m.isTopLevel(cn.name)) continue;
                if (cn.name.endsWith("/package-info") || cn.name.endsWith("/module-info")) continue;
                // in the hybrid build the rest of the surface is real bytecode (emitReal); only the engine's classes
                // are source, and a hand-written class is only used where it is one of those
                if (hybrid && !engineOwned(cn.name)) continue;
                Path dst = out.resolve(cn.name + ".java");
                Files.createDirectories(dst.getParent());
                String text = hw.hasClass(cn.name) && useHandWritten(cn.name, m) ? merge(cn) : topLevel(cn);
                Files.write(dst, text.getBytes(StandardCharsets.UTF_8));
            }
            // placeholders for types a signature names that exist nowhere we can see
            for (String p : m.placeholders) {
                if (p.indexOf('$') > 0) continue;          // nested placeholders go inside their outer's placeholder
                Path dst = out.resolve(p + ".java");
                if (Files.exists(dst)) continue;
                Files.createDirectories(dst.getParent());
                String pkg = p.lastIndexOf('/') > 0 ? p.substring(0, p.lastIndexOf('/')).replace('/', '.') : "";
                String simple = p.substring(p.lastIndexOf('/') + 1);
                StringBuilder b = new StringBuilder();
                if (!pkg.isEmpty()) b.append("package ").append(pkg).append(";\n\n");
                b.append("/** A type a Minecraft or Forge signature names that is in no library this shim is built against. */\n");
                b.append(m.interfaceUse.contains(p) ? "public interface " : "public class ").append(simple);
                // the one placeholder a vanilla signature narrows a return type to: it has to be what it narrows
                if (p.equals("net/minecraft/server/dedicated/DedicatedPlayerList"))
                    b.append(" extends net.minecraft.server.management.PlayerList {\n    public DedicatedPlayerList() { super(null); }\n");
                else b.append(" {\n");
                for (String q : m.placeholders)
                    if (q.startsWith(p + "$") && q.indexOf('$', p.length() + 1) < 0)
                        b.append("    public static class ").append(q.substring(p.length() + 1)).append(" {}\n");
                b.append("}\n");
                Files.write(dst, b.toString().getBytes(StandardCharsets.UTF_8));
            }
            // the stub table, so Stub.hit can name what it was called for
            Path table = out.resolve("slopcraft/forge/StubNames.java");
            Files.createDirectories(table.getParent());
            StringBuilder t = new StringBuilder("package slopcraft.forge;\n\n/** Generated by java/tools/ShimGen.java: the member each Stub.hit id stands for. */\n");
            t.append("final class StubNames {\n    private StubNames() {}\n    static String of(int id) {\n");
            t.append("        return id >= 0 && id < N.length ? N[id] : \"stub #\" + id;\n    }\n");
            t.append("    private static final String[] N = load();\n");
            t.append("    private static String[] load() {\n");
            t.append("        try (java.io.InputStream in = StubNames.class.getResourceAsStream(\"/slopcraft/forge/stubs.txt\")) {\n");
            t.append("            if (in == null) return new String[0];\n");
            t.append("            return new String(readAll(in), java.nio.charset.StandardCharsets.UTF_8).split(\"\\n\");\n");
            t.append("        } catch (java.io.IOException e) { return new String[0]; }\n    }\n");
            t.append("    private static byte[] readAll(java.io.InputStream in) throws java.io.IOException {\n");
            t.append("        java.io.ByteArrayOutputStream o = new java.io.ByteArrayOutputStream();\n");
            t.append("        byte[] b = new byte[8192]; int n; while ((n = in.read(b)) > 0) o.write(b, 0, n); return o.toByteArray();\n    }\n}\n");
            Files.write(table, t.toString().getBytes(StandardCharsets.UTF_8));
            Path names = out.resolve("slopcraft/forge/stubs.txt");
            Files.write(names, String.join("\n", stubNames).getBytes(StandardCharsets.UTF_8));
            // the generated members that are no-ops by design (java/tools/engine-noops.txt), for java/tools/ModScan.java
            Files.write(out.getParent().resolve("silent-members.txt"), String.join("\n", silentNames).getBytes(StandardCharsets.UTF_8));
            // every generated (not hand-written) method, "owner name+desc" under MCP names: java/tools/Transplant.java
            // gives the ones it may the real bodies of vanilla's
            Files.write(out.getParent().resolve("gen-members.txt"), String.join("\n", generatedMembers).getBytes(StandardCharsets.UTF_8));
            log("emitted %d classes (%d hand-written kept, %d generated), %d placeholders, %d stub members",
                classesTotal, classesHand, classesGen, m.placeholders.size(), stubNames.size());
        }

        static boolean visible(int acc) { return (acc & Opcodes.ACC_PRIVATE) == 0; }

        static Set<String> LIB_PACKAGES;
        static Set<String> libraryPackages() {
            if (LIB_PACKAGES == null) {
                LIB_PACKAGES = new HashSet<>();
                for (String t : libraryTypes) if (t.lastIndexOf('/') > 0) LIB_PACKAGES.add(t.substring(0, t.lastIndexOf('/')));
            }
            return LIB_PACKAGES;
        }

        // ---- a whole generated class

        String topLevel(ClassNode cn) {
            StringBuilder b = new StringBuilder();
            String pkg = cn.name.lastIndexOf('/') > 0 ? cn.name.substring(0, cn.name.lastIndexOf('/')).replace('/', '.') : "";
            if (!pkg.isEmpty()) b.append("package ").append(pkg).append(";\n\n");
            b.append("// Generated by java/tools/ShimGen.java from the Minecraft 1.12.2 / Forge 14.23.5.2860 bytecode.\n");
            b.append("// Hand-written wiring for this class belongs in java/src, which this generator merges with.\n");
            classDecl(b, cn, "", false);
            return b.toString();
        }

        void classDecl(StringBuilder b, ClassNode cn, String ind, boolean member) {
            classesTotal++;
            classesGen++;
            int acc = member ? m.innerAccess.getOrDefault(cn.name, cn.access) : cn.access;
            boolean itf = (cn.access & Opcodes.ACC_INTERFACE) != 0;
            boolean ann = (cn.access & Opcodes.ACC_ANNOTATION) != 0;
            boolean en = (cn.access & Opcodes.ACC_ENUM) != 0 && "java/lang/Enum".equals(cn.superName);
            annotations(b, cn.visibleAnnotations, ind, ann);
            b.append(ind);
            if ((acc & Opcodes.ACC_PUBLIC) != 0) b.append("public ");
            else if ((acc & Opcodes.ACC_PROTECTED) != 0) b.append("protected ");
            else if ((acc & Opcodes.ACC_PRIVATE) != 0) b.append("private ");
            if (member && (acc & Opcodes.ACC_STATIC) != 0 && !itf && !en) b.append("static ");
            if ((acc & Opcodes.ACC_ABSTRACT) != 0 && !itf && !en) b.append("abstract ");
            if ((acc & Opcodes.ACC_FINAL) != 0 && !itf && !en) b.append("final ");
            String simple = member ? m.simpleName.get(cn.name) : cn.name.substring(cn.name.lastIndexOf('/') + 1);
            if (ann) b.append("@interface ");
            else if (itf) b.append("interface ");
            else if (en) b.append("enum ");
            else b.append("class ");
            b.append(simple);
            ClassSig cs = ClassSig.parse(cn, m);
            b.append(cs.typeParams);
            if (!itf && !en && !ann && cs.superType != null && !cs.superType.equals("java.lang.Object")) b.append(" extends ").append(cs.superType);
            if (!cs.interfaces.isEmpty() && !ann) {
                b.append(itf ? " extends " : " implements ");
                b.append(String.join(", ", cs.interfaces));
            }
            b.append(" {\n");
            members(b, cn, ind + "    ", itf, ann, en, null);
            for (String inner : m.nested.getOrDefault(cn.name, Collections.emptyList())) {
                ClassNode ic = m.classes.get(inner);
                if (ic == null) continue;
                b.append('\n');
                classDecl(b, ic, ind + "    ", true);
            }
            b.append(ind).append("}\n");
        }

        // ---- members of a class, skipping those the hand-written version declares

        boolean forceConcrete, injectDefault;
        Map<String, String> typeSubst;

        static String substitute(String javaType, Map<String, String> subst) {
            String out = javaType;
            for (Map.Entry<String, String> e : subst.entrySet())
                out = out.replaceAll("\\b" + Pattern.quote(e.getKey()) + "\\b", Matcher.quoteReplacement(e.getValue()));
            return out;
        }

        /* Type variable -> the type this class passes for it, for each generic direct supertype. Only one level:
         * that is where vanilla's and Forge's enums implement their generic interfaces. */
        Map<String, String> supertypeBindings(ClassNode cn) {
            Map<String, String> out = new HashMap<>();
            if (cn.signature == null) return out;
            ClassSig cs = ClassSig.parse(cn, m);
            List<String> supers = new ArrayList<>(cs.interfaces);
            List<String> names = new ArrayList<>(cn.interfaces);
            if (cs.superType != null && cn.superName != null) { supers.add(cs.superType); names.add(cn.superName); }
            for (int i = 0; i < supers.size() && i < names.size(); i++) {
                String s = supers.get(i);
                int lt = s.indexOf('<');
                if (lt < 0) continue;
                List<String> args = splitTopLevel(s.substring(lt + 1, s.lastIndexOf('>')));
                ClassNode sup = m.classes.get(names.get(i));
                if (sup == null || sup.signature == null) continue;
                List<String> formals = new ArrayList<>();
                new SignatureReader(sup.signature).accept(new SignatureVisitor(ASM_API) {
                    @Override public void visitFormalTypeParameter(String n) { formals.add(n); }
                });
                for (int k = 0; k < formals.size() && k < args.size(); k++) out.putIfAbsent(formals.get(k), args.get(k).trim());
            }
            return out;
        }

        static List<String> splitTopLevel(String s) {
            List<String> out = new ArrayList<>();
            int depth = 0, start = 0;
            for (int i = 0; i < s.length(); i++) {
                char c = s.charAt(i);
                if (c == '<') depth++;
                else if (c == '>') depth--;
                else if (c == ',' && depth == 0) { out.add(s.substring(start, i)); start = i + 1; }
            }
            out.add(s.substring(start));
            return out;
        }

        void members(StringBuilder b, ClassNode cn, String ind, boolean itf, boolean ann, boolean en,
                     String handOwner) {
            boolean savedConcrete = forceConcrete, savedDefault = injectDefault;
            forceConcrete = en || (handOwner != null && !itf && !hw.abstractTypes.contains(handOwner));
            // A method added to a hand-written interface becomes a default method: every hand-written class that
            // implements the interface keeps compiling, and a mod calling or overriding it links the same.
            injectDefault = itf && handOwner != null && !ann;
            try {
                membersInner(b, cn, ind, itf, ann, en, handOwner);
                // A concrete class must implement every abstract method it inherits. Vanilla's enums do it in
                // their constants' bodies, which a stub does not have, so the methods go on the enum itself.
                if (!itf && !ann && (en || (cn.access & Opcodes.ACC_ABSTRACT) == 0) && handOwner == null)
                    for (MethodNode mn : m.missingAbstract(cn)) {
                        membersGen++;
                        boolean saved = forceConcrete;
                        forceConcrete = true;
                        // the method is declared in a generic supertype: its type variables stand for whatever
                        // this class passed that supertype (IHandshakeState<FMLHandshakeClientState>'s S)
                        typeSubst = supertypeBindings(cn);
                        method(b, cn, mn, ind, false, false);
                        typeSubst = null;
                        forceConcrete = saved;
                    }
            } finally { forceConcrete = savedConcrete; injectDefault = savedDefault; }
        }

        void membersInner(StringBuilder b, ClassNode cn, String ind, boolean itf, boolean ann, boolean en,
                          String handOwner) {
            Set<String> handMethods = handOwner != null ? hw.methods.getOrDefault(handOwner, Collections.emptySet()) : Collections.emptySet();
            Set<String> handFields = handOwner != null ? hw.fields.getOrDefault(handOwner, Collections.emptySet()) : Collections.emptySet();
            EnumPlan plan = en && handOwner == null ? enumPlan(cn) : null;
            EnumPlan savedPlan = curPlan;
            curPlan = plan;
            try { membersInner2(b, cn, ind, itf, ann, en, handOwner, handMethods, handFields, plan); }
            finally { curPlan = savedPlan; }
        }

        EnumPlan curPlan;

        void membersInner2(StringBuilder b, ClassNode cn, String ind, boolean itf, boolean ann, boolean en,
                           String handOwner, Set<String> handMethods, Set<String> handFields, EnumPlan plan) {
            if (en) {
                List<String> consts = new ArrayList<>();
                for (FieldNode f : cn.fields) if ((f.access & Opcodes.ACC_ENUM) != 0) consts.add(plan != null ? f.name + plan.args.get(f.name) : f.name);
                if (handOwner == null) {
                    b.append(ind).append(consts.isEmpty() ? ";" : String.join(", ", consts) + ";").append("\n");
                }
            }
            for (FieldNode f : cn.fields) {
                if (plan != null && (f.access & Opcodes.ACC_STATIC) == 0 && plan.assigned.contains(f.name)) {
                    // set by the rebuilt constructors: not final (a stub initializer would clash), not private
                    // (package access is the nearest a stub's field declaration spells without breaking nothing)
                    membersTotal++;
                    membersHand++;
                    int acc = f.access;
                    f.access = acc & ~(Opcodes.ACC_FINAL | Opcodes.ACC_PRIVATE);
                    try { field(b, cn, f, ind, itf); } finally { f.access = acc; }
                    continue;
                }
                if (!visible(f.access) || (f.access & Opcodes.ACC_SYNTHETIC) != 0) continue;
                if (en && (f.access & Opcodes.ACC_ENUM) != 0) continue;
                membersTotal++;
                if (handFields.contains(f.name)) { membersHand++; continue; }
                membersGen++;
                field(b, cn, f, ind, itf);
            }
            if (plan != null) {
                String simple = m.outerOf.containsKey(cn.name) ? m.simpleName.get(cn.name) : cn.name.substring(cn.name.lastIndexOf('/') + 1);
                for (String c : plan.ctors.values()) b.append(ind).append(simple).append(c).append('\n');
            }
            boolean hasCtor = false, implicitLost = false;
            for (MethodNode mn : cn.methods) {
                if ((mn.access & (Opcodes.ACC_SYNTHETIC | Opcodes.ACC_BRIDGE)) != 0) continue;
                if (mn.name.equals("<clinit>")) continue;
                if (en && (mn.name.equals("values") || mn.name.equals("valueOf")) && (mn.access & Opcodes.ACC_STATIC) != 0) continue;
                if (mn.name.equals("<init>")) hasCtor = true;
                if (!visible(mn.access) && !mn.name.equals("<init>")) continue;
                if (!visible(mn.access) && mn.name.equals("<init>") && !en) continue;
                if (en && mn.name.equals("<init>")) continue;         // an enum stub keeps the implicit constructor
                membersTotal++;
                String key = handKey(cn, mn);
                if (handMethods.contains(key)) {
                    membersHand++;
                    // a hand-written member that returns something else than vanilla's links under another
                    // descriptor: a mod compiled against vanilla gets NoSuchMethodError. Said here, at build time.
                    String hr = hw.returnTypes.get(handOwner + "#" + key);
                    if (hr != null && !mn.name.equals("<init>")) {
                        String vr = Type.getReturnType(mn.desc).getClassName();
                        if (!hr.equals(vr.replace('$', '.'))) log("WARNING: %s.%s returns %s by hand, %s in vanilla (a mod calling it will not link)",
                                                cn.name.replace('/', '.'), mn.name, hr, vr);
                        // static by hand and not in vanilla, or the other way round: a mod's call is an
                        // IncompatibleClassChangeError (Neat's Minecraft.isGuiEnabled())
                        boolean hs = hw.staticMethods.contains(handOwner + "#" + key), vs = (mn.access & Opcodes.ACC_STATIC) != 0;
                        if (hs != vs) log("WARNING: %s.%s is %s by hand, %s in vanilla (a mod calling it will not link)",
                                          cn.name.replace('/', '.'), mn.name, hs ? "static" : "an instance method", vs ? "static" : "an instance method");
                    }
                    continue;
                }
                // Java's implicit constructor: a hand-written class that declares none has the no-argument one
                if (handOwner != null && mn.name.equals("<init>") && !hw.ctorTypes.contains(handOwner)
                    && key.endsWith("()")) { membersHand++; continue; }
                if (!mn.name.equals("<init>") && (mn.access & Opcodes.ACC_STATIC) == 0 && (mn.access & Opcodes.ACC_ABSTRACT) == 0
                    && !itf && hw.inheritsConcrete(cn.name, key, m) && !TRANSPLANTED.contains(cn.name)) { membersHand++; continue; }
                if (mn.name.equals("<init>") && handOwner != null && !hw.ctorTypes.contains(handOwner)) implicitLost = true;
                // A hand-written class that constructs itself its own way (BlockStateContainer.StateImplementation
                // over SCBlockState) is not given vanilla's constructors too: their super calls would be vanilla's.
                if (handOwner != null && mn.name.equals("<init>") && hw.blankFinals.contains(handOwner)) { membersHand++; continue; }
                membersGen++;
                method(b, cn, mn, ind, itf, ann);
            }
            // a generated constructor would take away the implicit one the hand-written class and its subclasses use
            if (implicitLost) {
                String simple = m.outerOf.containsKey(cn.name) ? m.simpleName.get(cn.name) : cn.name.substring(cn.name.lastIndexOf('/') + 1);
                b.append(ind).append("public ").append(simple).append("() {").append(superCall(cn)).append(" }\n");
            }
            // a class with only private constructors still needs one a subclass stub can call
            if (!itf && !en && !ann && handOwner == null) {
                boolean visibleCtor = false;
                // (javac's synthetic accessor constructors - the ones a nested class uses to reach a private one -
                // are package-visible but are not ours to emit, so they do not count)
                for (MethodNode mn : cn.methods)
                    if (mn.name.equals("<init>") && visible(mn.access) && (mn.access & Opcodes.ACC_SYNTHETIC) == 0) visibleCtor = true;
                if (!visibleCtor && hasCtor) {
                    String simple = m.outerOf.containsKey(cn.name) ? m.simpleName.get(cn.name) : cn.name.substring(cn.name.lastIndexOf('/') + 1);
                    b.append(ind).append("protected ").append(simple).append("() {").append(superCall(cn)).append(" }\n");
                }
            }
        }

        String handKey(ClassNode cn, MethodNode mn) {
            String name = mn.name.equals("<init>") ? (m.outerOf.containsKey(cn.name) ? m.simpleName.get(cn.name) : cn.name.substring(cn.name.lastIndexOf('/') + 1)) : mn.name;
            StringBuilder s = new StringBuilder(name).append('(');
            Type[] args = Type.getArgumentTypes(mn.desc);
            int start = 0;
            // a non-static inner class's constructor has the outer instance as a hidden first parameter
            if (mn.name.equals("<init>") && m.outerOf.containsKey(cn.name)
                && (m.innerAccess.getOrDefault(cn.name, 0) & Opcodes.ACC_STATIC) == 0 && args.length > 0
                && args[0].getSort() == Type.OBJECT && args[0].getInternalName().equals(m.outerOf.get(cn.name))) start = 1;
            for (int i = start; i < args.length; i++) {
                if (i > start) s.append(',');
                s.append(erasedName(args[i]));
            }
            return s.append(')').toString();
        }

        String erasedName(Type t) {
            switch (t.getSort()) {
                case Type.ARRAY: {
                    StringBuilder s = new StringBuilder(erasedName(t.getElementType()));
                    for (int i = 0; i < t.getDimensions(); i++) s.append("[]");
                    return s.toString();
                }
                case Type.OBJECT: return m.javaName(t.getInternalName());
                default: return t.getClassName();
            }
        }

        // ---- a generated enum, rebuilt from its bytecode

        /* An engine-owned enum is still a value: real code switches on it, reads its names (a PropertyEnum made of
         * TileEntityStructure.Mode fails on the first duplicate name), and looks things up by its fields. Most are
         * plain: constants built from literals by constructors that copy their parameters into fields, and
         * getters that return those fields. Such an enum is emitted as it is - constants with their arguments, the
         * constructors, the getters - and anything else in it stays a stub. An enum that is not plain (a constant
         * with a body, a constructor that computes) is emitted as before, every constant and member a stub. */
        static final class EnumPlan {
            final Map<String, String> args = new LinkedHashMap<>();       // constant -> "(a, b)" or ""
            final Map<String, String> ctors = new LinkedHashMap<>();      // ctor desc -> "(params) { body }"
            final Set<String> assigned = new HashSet<>();                 // instance fields the constructors set
            final Map<String, String> bodies = new HashMap<>();           // name+desc -> body source
        }

        final Map<String, EnumPlan> enumPlans = new HashMap<>();

        EnumPlan enumPlan(ClassNode cn) {
            if (enumPlans.containsKey(cn.name)) return enumPlans.get(cn.name);
            EnumPlan p;
            try { p = buildEnumPlan(cn); } catch (RuntimeException e) { p = null; }
            enumPlans.put(cn.name, p);
            return p;
        }

        EnumPlan buildEnumPlan(ClassNode shape) {
            byte[] src = sourceBytes.get(shape.name);
            if (src == null) return null;
            ClassNode cn = new ClassNode();
            new ClassReader(src).accept(new ClassRemapper(cn, NOTCH), 0);
            int consts = 0;
            for (FieldNode f : cn.fields) if ((f.access & Opcodes.ACC_ENUM) != 0) consts++;
            EnumPlan p = new EnumPlan();
            Map<String, MethodNode> ctors = new HashMap<>();
            MethodNode clinit = null;
            for (MethodNode mn : cn.methods) {
                if (mn.name.equals("<init>")) ctors.put(mn.desc, mn);
                if (mn.name.equals("<clinit>")) clinit = mn;
            }
            if (clinit == null) return null;
            // the constants: NEW this, DUP, name, ordinal, arguments..., INVOKESPECIAL <init>, PUTSTATIC
            List<AbstractInsnNode> run = new ArrayList<>();
            boolean inConst = false;
            String pendingDesc = null;
            Set<String> usedCtors = new LinkedHashSet<>();
            for (AbstractInsnNode in : clinit.instructions.toArray()) {
                if (in.getOpcode() < 0) continue;                          // labels, line numbers, frames
                if (p.args.size() == consts) break;                        // the static state after them is the engine's
                if (!inConst) {
                    // anything but NEW of this class - a constant with a body is NEW of a subclass - is not plain
                    if (in.getOpcode() != Opcodes.NEW || !((TypeInsnNode) in).desc.equals(cn.name)) return null;
                    inConst = true;
                    run.clear();
                    continue;
                }
                if (in.getOpcode() == Opcodes.INVOKESPECIAL) {
                    MethodInsnNode mi = (MethodInsnNode) in;
                    if (!mi.owner.equals(cn.name) || !mi.name.equals("<init>")) return null;
                    pendingDesc = mi.desc;
                    continue;
                }
                if (in.getOpcode() == Opcodes.PUTSTATIC) {
                    FieldInsnNode fi = (FieldInsnNode) in;
                    if (pendingDesc == null || !fi.owner.equals(cn.name) || run.size() < 3) return null;
                    Type[] at = Type.getArgumentTypes(pendingDesc);
                    if (run.size() - 1 != at.length) return null;          // run: DUP, name, ordinal, arguments
                    List<String> vals = new ArrayList<>();
                    for (int i = 3; i < run.size(); i++) {
                        String v = constant(run.get(i), at[i - 1], cn.name);
                        if (v == null) return null;
                        vals.add(v);
                    }
                    p.args.put(fi.name, vals.isEmpty() ? "" : "(" + String.join(", ", vals) + ")");
                    usedCtors.add(pendingDesc);
                    pendingDesc = null;
                    inConst = false;
                    continue;
                }
                run.add(in);
            }
            if (p.args.size() != consts) return null;
            // the constructors: Enum's, then this.field = parameter (or a literal), and nothing else
            for (String desc : usedCtors) {
                MethodNode mn = ctors.get(desc);
                if (mn == null) return null;
                Type[] at = Type.getArgumentTypes(desc);
                Map<Integer, Integer> slotToParam = new HashMap<>();
                int slot = 1;
                for (int i = 0; i < at.length; i++) { slotToParam.put(slot, i); slot += at[i].getSize(); }
                List<AbstractInsnNode> ins = new ArrayList<>();
                for (AbstractInsnNode in : mn.instructions.toArray()) if (in.getOpcode() >= 0) ins.add(in);
                // ALOAD 0, ALOAD 1, ILOAD 2, INVOKESPECIAL java/lang/Enum.<init>
                if (ins.size() < 5 || ins.get(3).getOpcode() != Opcodes.INVOKESPECIAL
                    || !((MethodInsnNode) ins.get(3)).owner.equals("java/lang/Enum")) return null;
                StringBuilder body = new StringBuilder();
                int i = 4;
                while (i < ins.size()) {
                    AbstractInsnNode a = ins.get(i);
                    if (a.getOpcode() == Opcodes.RETURN) { i++; continue; }
                    if (a.getOpcode() != Opcodes.ALOAD || ((VarInsnNode) a).var != 0 || i + 2 >= ins.size()) return null;
                    AbstractInsnNode v = ins.get(i + 1), put = ins.get(i + 2);
                    if (put.getOpcode() != Opcodes.PUTFIELD || !((FieldInsnNode) put).owner.equals(cn.name)) return null;
                    FieldInsnNode fi = (FieldInsnNode) put;
                    String val;
                    if (v instanceof VarInsnNode) {
                        Integer pi = slotToParam.get(((VarInsnNode) v).var);
                        if (pi == null || pi < 2) return null;
                        val = "p" + pi;
                    } else if ((val = constant(v, Type.getType(fi.desc), cn.name)) == null) return null;
                    body.append(" this.").append(fi.name).append(" = ").append(val).append(';');
                    p.assigned.add(fi.name);
                    i += 3;
                }
                StringBuilder sig = new StringBuilder("(");
                for (int k = 2; k < at.length; k++) {
                    if (k > 2) sig.append(", ");
                    sig.append(typeName(at[k])).append(" p").append(k);
                }
                p.ctors.put(desc, sig.append(") {").append(body).append(" }").toString());
            }
            // the getters: return this.field, of a field a constructor sets
            for (MethodNode mn : cn.methods) {
                if ((mn.access & Opcodes.ACC_STATIC) != 0 || mn.name.startsWith("<")) continue;
                List<AbstractInsnNode> ins = new ArrayList<>();
                for (AbstractInsnNode in : mn.instructions.toArray()) if (in.getOpcode() >= 0) ins.add(in);
                if (ins.size() != 3 || ins.get(0).getOpcode() != Opcodes.ALOAD || ins.get(1).getOpcode() != Opcodes.GETFIELD) continue;
                FieldInsnNode fi = (FieldInsnNode) ins.get(1);
                if (!fi.owner.equals(cn.name) || !p.assigned.contains(fi.name)) continue;
                if (!Type.getReturnType(mn.desc).equals(Type.getType(fi.desc))) continue;
                p.bodies.put(mn.name + mn.desc, " return this." + fi.name + ";");
            }
            return p;
        }

        /* One instruction that pushes a value known at compile time, as source of the type it is passed as. */
        String constant(AbstractInsnNode in, Type t, String self) {
            int op = in.getOpcode();
            Object v = null;
            if (op >= Opcodes.ICONST_M1 && op <= Opcodes.ICONST_5) v = op - Opcodes.ICONST_0;
            else if (op == Opcodes.BIPUSH || op == Opcodes.SIPUSH) v = ((IntInsnNode) in).operand;
            else if (op == Opcodes.LCONST_0 || op == Opcodes.LCONST_1) v = (long) (op - Opcodes.LCONST_0);
            else if (op >= Opcodes.FCONST_0 && op <= Opcodes.FCONST_2) v = (float) (op - Opcodes.FCONST_0);
            else if (op == Opcodes.DCONST_0 || op == Opcodes.DCONST_1) v = (double) (op - Opcodes.DCONST_0);
            else if (op == Opcodes.LDC) {
                v = ((LdcInsnNode) in).cst;
                if (v instanceof Type) return typeName((Type) v) + ".class";
            } else if (op == Opcodes.ACONST_NULL) return "(" + typeName(t) + ") null";
            else if (op == Opcodes.GETSTATIC) {
                FieldInsnNode fi = (FieldInsnNode) in;
                if (fi.owner.equals(self)) return null;
                ClassNode owner = m.classes.get(fi.owner);
                // another class's enum constant or public static final: readable from here as it is
                boolean ok = false;
                if (owner != null) for (FieldNode f : owner.fields)
                    if (f.name.equals(fi.name) && (f.access & Opcodes.ACC_STATIC) != 0 && (f.access & Opcodes.ACC_PUBLIC) != 0
                        && ((f.access & Opcodes.ACC_ENUM) != 0 || (f.access & Opcodes.ACC_FINAL) != 0)) ok = true;
                if (!ok) return null;
                m.need(fi.owner);
                return m.javaName(fi.owner) + "." + fi.name;
            }
            if (v instanceof Integer) {
                switch (t.getSort()) {
                    case Type.INT: case Type.BOOLEAN: case Type.CHAR: case Type.BYTE: case Type.SHORT: return literal(v, t);
                    default: return null;
                }
            }
            if (v instanceof String && t.getSort() == Type.OBJECT) return literal(v, t);
            if (v instanceof Long && t.getSort() == Type.LONG) return literal(v, t);
            if (v instanceof Float && t.getSort() == Type.FLOAT) return literal(v, t);
            if (v instanceof Double && t.getSort() == Type.DOUBLE) return literal(v, t);
            return null;
        }

        /* The values vanilla's (or Forge's) static initializer gives the class's non-final static fields, where each is
         * one literal (ICONST/BIPUSH/SIPUSH/LDC, then PUTSTATIC to it, once): a generated field starts with it rather
         * than with Java's zero (GuiIngameForge's left_height of 39, a flag that is on by default). Anything computed,
         * or another class's value, stays the engine's to set. */
        final Map<String, Map<String, String>> staticInits = new HashMap<>();

        Map<String, String> staticInits(ClassNode shape) {
            Map<String, String> got = staticInits.get(shape.name);
            if (got != null) return got;
            got = new HashMap<>();
            staticInits.put(shape.name, got);
            byte[] src = sourceBytes.get(shape.name);
            if (src == null) return got;
            try {
                ClassNode cn = new ClassNode();
                new ClassReader(src).accept(new ClassRemapper(cn, NOTCH), 0);
                MethodNode clinit = null;
                for (MethodNode mn : cn.methods) if (mn.name.equals("<clinit>")) clinit = mn;
                if (clinit == null) return got;
                Map<String, Integer> puts = new HashMap<>();
                AbstractInsnNode prev = null;
                for (AbstractInsnNode in : clinit.instructions.toArray()) {
                    if (in.getOpcode() < 0) continue;
                    if (in.getOpcode() == Opcodes.PUTSTATIC && ((FieldInsnNode) in).owner.equals(cn.name)) {
                        FieldInsnNode fi = (FieldInsnNode) in;
                        puts.merge(fi.name, 1, Integer::sum);
                        String v = null;
                        if (prev != null && prev.getOpcode() != Opcodes.GETSTATIC && prev.getOpcode() != Opcodes.ACONST_NULL
                            && !(prev instanceof LdcInsnNode && ((LdcInsnNode) prev).cst instanceof Type))
                            v = constant(prev, Type.getType(fi.desc), cn.name);
                        if (v != null) got.put(fi.name, v);
                    }
                    prev = in;
                }
                for (Map.Entry<String, Integer> e : puts.entrySet()) if (e.getValue() > 1) got.remove(e.getKey());
            } catch (RuntimeException e) { got.clear(); }
            return got;
        }

        // ---- a field

        void field(StringBuilder b, ClassNode cn, FieldNode f, String ind, boolean itf) {
            b.append(ind);
            if (!itf) {
                if ((f.access & Opcodes.ACC_PUBLIC) != 0) b.append("public ");
                else if ((f.access & Opcodes.ACC_PROTECTED) != 0) b.append("protected ");
                if ((f.access & Opcodes.ACC_STATIC) != 0) b.append("static ");
                if ((f.access & Opcodes.ACC_FINAL) != 0) b.append("final ");
                if ((f.access & Opcodes.ACC_VOLATILE) != 0) b.append("volatile ");
                if ((f.access & Opcodes.ACC_TRANSIENT) != 0) b.append("transient ");
            }
            String type = f.signature != null ? typeFromSignature(f.signature, true) : typeName(Type.getType(f.desc));
            b.append(type).append(' ').append(f.name);
            boolean fin = (f.access & Opcodes.ACC_FINAL) != 0 || itf;
            String init = f.value == null && !fin && (f.access & Opcodes.ACC_STATIC) != 0 ? staticInits(cn).get(f.name) : null;
            if (f.value != null) b.append(" = ").append(literal(f.value, Type.getType(f.desc)));
            else if (init != null) b.append(" = ").append(init);
            else if (fin) {
                // Not a constant: "final boolean isRemote = false" would be a compile-time constant, and javac
                // would inline false into anything compiled against it instead of reading the field. Only a
                // field vanilla itself declares with a ConstantValue (above) may be one.
                Type ft = Type.getType(f.desc);
                if (ft.getSort() == Type.OBJECT && !ft.getInternalName().equals("java/lang/String") || ft.getSort() == Type.ARRAY)
                    b.append(" = null");
                else b.append(" = slopcraft.forge.Stub.").append(ft.getSort() == Type.OBJECT ? "str" : String.valueOf(ft.getDescriptor().charAt(0))).append("()");
            }
            b.append(";\n");
        }

        // ---- a method or constructor

        void method(StringBuilder b, ClassNode cn, MethodNode mn, String ind, boolean itf, boolean ann) {
            boolean ctor = mn.name.equals("<init>");
            boolean isStatic = (mn.access & Opcodes.ACC_STATIC) != 0;
            boolean isAbstract = (mn.access & Opcodes.ACC_ABSTRACT) != 0;
            b.append(ind);
            if (!itf) {
                if ((mn.access & Opcodes.ACC_PUBLIC) != 0) b.append("public ");
                else if ((mn.access & Opcodes.ACC_PROTECTED) != 0) b.append("protected ");
                else if ((mn.access & Opcodes.ACC_PRIVATE) != 0) b.append("private ");
            }
            if (isStatic) b.append("static ");
            // an abstract method can only go where the host is abstract: a generated enum (whose constants are
            // emitted without bodies) and a hand-written concrete class get a body instead
            if (forceConcrete && !itf) isAbstract = false;
            if (injectDefault && itf && !isStatic) isAbstract = false;
            if (isAbstract && !itf) b.append("abstract ");
            if (itf && !isAbstract && !isStatic) b.append("default ");
            if ((mn.access & Opcodes.ACC_FINAL) != 0 && !itf) b.append("final ");
            if ((mn.access & Opcodes.ACC_SYNCHRONIZED) != 0) b.append("synchronized ");

            MethodSig ms = MethodSig.parse(mn, this);
            if (typeSubst != null && !typeSubst.isEmpty()) {
                ms.ret = substitute(ms.ret, typeSubst);
                for (int i = 0; i < ms.params.size(); i++) ms.params.set(i, substitute(ms.params.get(i), typeSubst));
            }
            if (!ms.typeParams.isEmpty()) b.append(ms.typeParams).append(' ');
            String simple = m.outerOf.containsKey(cn.name) ? m.simpleName.get(cn.name) : cn.name.substring(cn.name.lastIndexOf('/') + 1);
            if (ctor) b.append(simple);
            else b.append(ms.ret).append(' ').append(mn.name);
            b.append('(');
            List<String> params = ms.params;
            int start = 0;
            if (ctor && m.outerOf.containsKey(cn.name) && (m.innerAccess.getOrDefault(cn.name, 0) & Opcodes.ACC_STATIC) == 0
                && params.size() > 0 && Type.getArgumentTypes(mn.desc).length > 0
                && Type.getArgumentTypes(mn.desc)[0].getSort() == Type.OBJECT
                && Type.getArgumentTypes(mn.desc)[0].getInternalName().equals(m.outerOf.get(cn.name))
                && ms.fromDescriptor) start = 1;
            List<String> names = paramNames(cn, mn, params.size() - start);
            for (int i = start; i < params.size(); i++) {
                if (i > start) b.append(", ");
                String p = params.get(i);
                if (i == params.size() - 1 && (mn.access & Opcodes.ACC_VARARGS) != 0 && p.endsWith("[]"))
                    p = p.substring(0, p.length() - 2) + "...";
                b.append(p).append(' ').append(names.get(i - start));
            }
            b.append(')');
            if (mn.exceptions != null && !mn.exceptions.isEmpty()) {
                b.append(" throws ");
                List<String> ex = new ArrayList<>();
                for (String e : mn.exceptions) { m.need(e); ex.add(m.javaName(e)); }
                b.append(String.join(", ", ex));
            }
            if (ann) {
                if (mn.annotationDefault != null) b.append(" default ").append(annValue(mn.annotationDefault, Type.getReturnType(mn.desc)));
                b.append(";\n");
                return;
            }
            if (isAbstract || (mn.access & Opcodes.ACC_NATIVE) != 0 && false) { b.append(";\n"); return; }
            String real = curPlan != null && !ctor && (mn.access & Opcodes.ACC_STATIC) == 0 ? curPlan.bodies.get(mn.name + mn.desc) : null;
            if (real != null) { b.append(" {").append(real).append(" }\n"); membersGen--; membersHand++; return; }
            int id = stubId++;
            stubNames.add(cn.name.replace('/', '.') + "." + (ctor ? "<init>" : mn.name) + mn.desc);
            generatedMembers.add(cn.name + " " + mn.name + mn.desc);
            b.append(" {");
            if (ctor) {
                // the constructor's own parameters are passed on where the superclass constructor takes the same type
                // (an entity's World): a generated EntityMob(World) is EntityCreature(world), not EntityCreature(null),
                // so a mod's constructor (or the applyEntityAttributes it runs) finds its world
                curCtorTypes = new ArrayList<>(params.subList(start, params.size()));
                curCtorNames = names;
                try { b.append(superCall(cn)); } finally { curCtorTypes = null; curCtorNames = null; }
            }
            // an entity class's constructor is wired: an entity is a view of the engine's (see Entity), and the
            // constructor chain that ends in the hand-written Entity and EntityLivingBase is all it needs. So is a
            // renderer's: one is only ever made to ask it for its texture (RenderingRegistry.sc_texture)
            // and so are a view's own update hooks: the engine runs vanilla's tick of the entity (and has its data),
            // so a mod's super.onLivingUpdate() / super.entityInit() is rightly a no-op here, not a gap
            boolean engineRuns = !ctor && isEntityView(cn) && ENGINE_RUN_HOOKS.contains(mn.name + mn.desc);
            // vanilla's AI tasks: the engine runs a mob's AI, so the task objects a mod's initEntityAI makes (and a
            // task of its own calling up into EntityAIBase) are only ever there to exist - not a gap to report
            if (cn.name.startsWith("net/minecraft/entity/ai/EntityAI")) engineRuns = true;
            // a constructor too, when the whole class is a no-op by design (a Framebuffer, a GuiToast)
            boolean silent = silent(cn.name, ctor ? "<init>" : mn.name);
            if (silent) silentNames.add(cn.name.replace('/', '.') + "." + mn.name + mn.desc);
            if (!(ctor && isEntityView(cn)) && !engineRuns && !silent) b.append(" slopcraft.forge.Stub.hit(").append(id).append(");");
            if (!ctor) {
                Type rt = Type.getReturnType(mn.desc);
                if (rt.getSort() != Type.VOID) b.append(" return ").append(stubReturn(rt, ms.ret)).append(';');
            }
            b.append(" }\n");
        }

        /* What a stub returns. A primitive's zero; for a reference, the neutral value of its type where there is one
         * (slopcraft.forge.Neutral: an empty list or map, ItemStack.EMPTY, air, the origin, "", an empty array), so
         * a mod that iterates or dereferences what an unwired getter gave it carries on as it would with nothing
         * there, instead of failing with a NullPointerException; null for everything else. */
        String stubReturn(Type rt, String javaType) {
            if (rt.getSort() != Type.OBJECT && rt.getSort() != Type.ARRAY) return zero(rt, javaType);
            if (!fullShim) return "null";       // the loader-only shim has no slopcraft.forge.Neutral
            if (rt.getSort() == Type.OBJECT && !Neutral.HAS.contains(rt.getInternalName())) return "null";
            String cls = typeName(rt);
            // a type variable (<T extends List> T) erases to its bound, which is not what the caller's T is
            String declared = javaType.replaceAll("<.*>", "").trim();
            String simple = cls.substring(cls.lastIndexOf('.') + 1);
            if (!declared.equals(cls) && !declared.endsWith("." + simple) && !declared.equals(simple)) return "null";
            return "(" + javaType + ") slopcraft.forge.Neutral.of(" + cls + ".class)";
        }

        /** the types slopcraft.forge.Neutral has a neutral value for (keep the two in step) */
        static final class Neutral {
            static final Set<String> HAS = new HashSet<>(Arrays.asList(
                "java/util/List", "java/util/ArrayList", "java/util/Collection", "java/lang/Iterable", "java/util/Set",
                "java/util/HashSet", "java/util/Map", "java/util/HashMap", "java/util/Iterator", "java/util/Optional",
                "java/lang/String", "java/util/stream/Stream", "java/lang/Integer", "java/lang/Boolean", "java/lang/Float",
                "java/lang/Double", "java/lang/Long", "com/google/common/base/Optional", "com/google/common/collect/ImmutableList",
                "com/google/common/collect/ImmutableSet", "com/google/common/collect/ImmutableMap",
                "net/minecraft/item/ItemStack", "net/minecraft/util/NonNullList", "net/minecraft/block/state/IBlockState",
                "net/minecraft/util/math/BlockPos", "net/minecraft/util/math/Vec3d", "net/minecraft/nbt/NBTTagCompound",
                "net/minecraft/nbt/NBTTagList", "net/minecraft/util/text/ITextComponent", "net/minecraft/util/EnumActionResult"));
        }

        static final Set<String> ENGINE_RUN_HOOKS = new HashSet<>(Arrays.asList(
            "onUpdate()V", "onLivingUpdate()V", "onEntityUpdate()V", "updateAITasks()V", "entityInit()V",
            "updateLeashedState()V", "onDeathUpdate()V", "updateEntityActionState()V"));

        boolean isEntityView(ClassNode cn) {
            Set<String> seen = new HashSet<>();
            if (cn.name.equals("net/minecraft/client/renderer/entity/Render")) return true;
            for (String c = cn.superName; c != null && seen.add(c); ) {
                if (c.equals("net/minecraft/entity/Entity") || c.equals("net/minecraft/client/renderer/entity/Render")) return true;
                ClassNode sc = m.classes.get(c);
                c = sc == null ? null : sc.superName;
            }
            return false;
        }

        List<String> paramNames(ClassNode cn, MethodNode mn, int n) {
            List<String> out = new ArrayList<>();
            // Forge's own sources
            if (cn.name.startsWith("net/minecraftforge/")) {
                String top = cn.name.indexOf('$') > 0 ? cn.name.substring(0, cn.name.indexOf('$')) : cn.name;
                String name = mn.name.equals("<init>") ? (m.outerOf.containsKey(cn.name) ? m.simpleName.get(cn.name) : top.substring(top.lastIndexOf('/') + 1)) : mn.name;
                List<String[]> cands = forgeParams.get(top + "#" + name + "/" + n);
                if (cands != null) {
                    String[] pick = cands.get(0);
                    if (cands.size() > 1) {
                        Type[] at = Type.getArgumentTypes(mn.desc);
                        int off = at.length - n;
                        for (String[] c : cands) {
                            boolean ok = true;
                            for (int i = 0; i < n && ok; i++) {
                                String want = simpleOf(at[off + i]);
                                if (!c[i].equals(want)) ok = false;
                            }
                            if (ok) { pick = c; break; }
                        }
                    }
                    for (int i = 0; i < n; i++) out.add(pick[n + i]);
                }
            }
            if (out.isEmpty() && n > 0) {
                // MCP: p_<srg number>_<local index>_ for vanilla methods
                String srg = srgOf(mn.name);
                if (srg != null && srg.startsWith("func_")) {
                    String num = srg.substring(5, srg.indexOf('_', 5));
                    int idx = (mn.access & Opcodes.ACC_STATIC) != 0 ? 0 : 1;
                    Type[] at = Type.getArgumentTypes(mn.desc);
                    for (int i = 0; i < at.length; i++) {
                        String pn = srgParam.get("p_" + num + "_" + idx + "_");
                        out.add(pn);
                        idx += at[i].getSize();
                    }
                    if (out.size() != n) out.clear();
                }
            }
            // fill gaps, then make every name a legal and unique identifier
            List<String> fixed = new ArrayList<>();
            Set<String> used = new HashSet<>();
            for (int i = 0; i < n; i++) {
                String s = i < out.size() ? out.get(i) : null;
                if (s == null || s.isEmpty() || !Character.isJavaIdentifierStart(s.charAt(0)) || KEYWORDS.contains(s)) s = "p" + i;
                while (used.contains(s)) s = s + "_";
                used.add(s);
                fixed.add(s);
            }
            return fixed;
        }

        static String simpleOf(Type t) {
            if (t.getSort() == Type.ARRAY) {
                StringBuilder s = new StringBuilder(simpleOf(t.getElementType()));
                for (int i = 0; i < t.getDimensions(); i++) s.append("[]");
                return s.toString();
            }
            if (t.getSort() != Type.OBJECT) return t.getClassName();
            String n = t.getInternalName();
            n = n.substring(n.lastIndexOf('/') + 1);
            return n.substring(n.lastIndexOf('$') + 1);
        }

        static String srgOf(String mcpName) {
            if (mcpToSrgMethod == null) {
                mcpToSrgMethod = new HashMap<>();
                for (Map.Entry<String, String> e : srgToMcp.entrySet())
                    if (e.getKey().startsWith("func_")) mcpToSrgMethod.putIfAbsent(e.getValue(), e.getKey());
            }
            if (mcpName.startsWith("func_")) return mcpName;
            return mcpToSrgMethod.get(mcpName);
        }

        /* the parameters of the constructor being emitted (null outside one), and which of them a super call used */
        List<String> curCtorTypes, curCtorNames;

        /** the name of an unused parameter of the constructor being emitted whose (reference) type is javaType */
        String passThrough(String javaType, Set<Integer> used) {
            if (curCtorTypes == null || javaType == null) return null;
            String want = eraseGenerics(javaType.trim());
            if (want.indexOf('.') < 0 && Character.isLowerCase(want.isEmpty() ? 'a' : want.charAt(0))) return null;   // a primitive
            for (int j = 0; j < curCtorTypes.size() && j < curCtorNames.size(); j++) {
                if (used.contains(j)) continue;
                String have = eraseGenerics(curCtorTypes.get(j).trim());
                if (have.endsWith("...")) continue;
                boolean same = have.equals(want)
                    || (want.indexOf('.') < 0 && have.substring(have.lastIndexOf('.') + 1).equals(want));
                if (same) { used.add(j); return curCtorNames.get(j); }
            }
            return null;
        }

        static String eraseGenerics(String t) {
            int lt = t.indexOf('<');
            return lt < 0 ? t : t.substring(0, lt) + t.substring(t.lastIndexOf('>') + 1);
        }

        /* A constructor stub has to call a superclass constructor that exists. The first visible one is used, with
         * zero arguments cast to their exact types so overloads cannot be ambiguous - or, where the constructor being
         * emitted has a parameter of the same type, that parameter (passThrough). */
        String superCall(ClassNode cn) {
            Set<Integer> used = new HashSet<>();
            // the superclass the constructor will actually run against: what the hand-written source says, if this
            // class is hand-written and says something different from vanilla
            String superName = hw.superOf.getOrDefault(cn.name, cn.superName);
            if (superName == null || superName.equals("java/lang/Object") || superName.equals("java/lang/Enum")) return "";
            // a hand-written superclass with constructors of its own: call one of those, they are certain to exist
            if (hw.ctorTypes.contains(superName)) {
                List<List<String>> cs = hw.ctors(superName);
                List<String> best = null;
                for (List<String> c : cs) if (best == null || c.size() < best.size()) best = c;
                if (best == null || best.isEmpty()) return "";
                StringBuilder s = new StringBuilder(" super(");
                for (int i = 0; i < best.size(); i++) {
                    if (i > 0) s.append(", ");
                    String t = best.get(i).trim();
                    switch (t) {
                        case "boolean": s.append("false"); break;
                        case "char": s.append("(char) 0"); break;
                        case "byte": s.append("(byte) 0"); break;
                        case "short": s.append("(short) 0"); break;
                        case "int": s.append("0"); break;
                        case "long": s.append("0L"); break;
                        case "float": s.append("0.0F"); break;
                        case "double": s.append("0.0D"); break;
                        default: {
                            String pass = passThrough(t, used);
                            s.append("(").append(t.endsWith("[]") && best.size() - 1 == i ? t : t).append(") ").append(pass != null ? pass : "null");
                        }
                    }
                }
                return s.append(");").toString();
            }
            if (!superName.equals(cn.superName)) return librarySuperCall(superName);
            ClassNode sup = m.classes.get(cn.superName);
            if (sup == null) {
                // a library or JDK superclass: find a constructor by reflection over the platform, else assume no-arg
                return librarySuperCall(cn.superName);
            }
            MethodNode best = null;
            for (MethodNode mn : sup.methods) {
                if (!mn.name.equals("<init>")) continue;
                if ((mn.access & Opcodes.ACC_PRIVATE) != 0) continue;
                if ((mn.access & Opcodes.ACC_SYNTHETIC) != 0) continue;
                if (best == null || Type.getArgumentTypes(mn.desc).length < Type.getArgumentTypes(best.desc).length) best = mn;
            }
            if (best == null) {
                boolean any = false;
                for (MethodNode mn : sup.methods) if (mn.name.equals("<init>")) any = true;
                // only private constructors: the generated protected no-arg one (see members) is the one to call
                return any ? " super();" : "";
            }
            Type[] at = Type.getArgumentTypes(best.desc);
            int start = 0;
            if (m.outerOf.containsKey(sup.name) && (m.innerAccess.getOrDefault(sup.name, 0) & Opcodes.ACC_STATIC) == 0
                && at.length > 0 && at[0].getSort() == Type.OBJECT && at[0].getInternalName().equals(m.outerOf.get(sup.name))) start = 1;
            if (at.length - start == 0) return "";
            // A parameter declared with a type variable is left uncast: the subclass may have bound it (FMLNetworkEvent
            // <INetHandlerPlayClient>), and a cast to the erasure would then be the wrong type.
            List<String> generic = null;
            if (best.signature != null) {
                MethodSig gs = MethodSig.parse(best, this);
                if (!gs.fromDescriptor) generic = gs.params;
            }
            int goff = generic == null ? 0 : (at.length - generic.size());
            StringBuilder s = new StringBuilder(" super(");
            for (int i = start; i < at.length; i++) {
                if (i > start) s.append(", ");
                String g = generic != null && i - goff >= 0 && i - goff < generic.size() ? generic.get(i - goff) : null;
                if (g != null && at[i].getSort() == Type.OBJECT && isTypeVariable(g)) { s.append("null"); continue; }
                String tn = typeName(at[i]);
                String pass = at[i].getSort() == Type.OBJECT ? passThrough(tn, used) : null;
                s.append("(").append(tn).append(") ").append(pass != null ? pass : zero(at[i], tn));
            }
            return s.append(");").toString();
        }

        static boolean isTypeVariable(String javaType) {
            return !javaType.isEmpty() && javaType.indexOf('.') < 0 && javaType.indexOf('<') < 0 && javaType.indexOf('[') < 0
                && Character.isUpperCase(javaType.charAt(0));
        }

        String librarySuperCall(String internal) {
            try {
                Class<?> c = Class.forName(internal.replace('/', '.'), false, libLoader());
                java.lang.reflect.Constructor<?> best = null;
                for (java.lang.reflect.Constructor<?> k : c.getDeclaredConstructors()) {
                    int mod = k.getModifiers();
                    if (java.lang.reflect.Modifier.isPrivate(mod)) continue;
                    if (best == null || k.getParameterCount() < best.getParameterCount()) best = k;
                }
                if (best == null || best.getParameterCount() == 0) return "";
                StringBuilder s = new StringBuilder(" super(");
                Class<?>[] pt = best.getParameterTypes();
                java.lang.reflect.Type[] gpt = best.getGenericParameterTypes();
                for (int i = 0; i < pt.length; i++) {
                    if (i > 0) s.append(", ");
                    if (gpt.length == pt.length && gpt[i] instanceof java.lang.reflect.TypeVariable) { s.append("null"); continue; }
                    Type t = Type.getType(pt[i]);
                    String tn = typeName(t);
                    s.append("(").append(tn).append(") ").append(zero(t, tn));
                }
                return s.append(");").toString();
            } catch (Throwable t) {
                return "";
            }
        }

        static ClassLoader LIB;
        static ClassLoader libLoader() throws Exception {
            if (LIB == null) {
                List<java.net.URL> urls = new ArrayList<>();
                for (String j : libJars) urls.add(Paths.get(j).toUri().toURL());
                LIB = new java.net.URLClassLoader(urls.toArray(new java.net.URL[0]), jdkLoader());
            }
            return LIB;
        }

        // ---- types

        String typeName(Type t) {
            switch (t.getSort()) {
                case Type.ARRAY: {
                    StringBuilder s = new StringBuilder(typeName(t.getElementType()));
                    for (int i = 0; i < t.getDimensions(); i++) s.append("[]");
                    return s.toString();
                }
                case Type.OBJECT: {
                    String n = t.getInternalName();
                    m.need(n);
                    return m.javaName(n);
                }
                default: return t.getClassName();
            }
        }

        String typeFromSignature(String sig, boolean isField) {
            TypePrinter tp = new TypePrinter(this);
            new SignatureReader(sig).acceptType(tp);
            return tp.toString();
        }

        static String zero(Type t, String javaType) {
            switch (t.getSort()) {
                case Type.BOOLEAN: return "false";
                case Type.CHAR: return "(char) 0";
                case Type.BYTE: return "(byte) 0";
                case Type.SHORT: return "(short) 0";
                case Type.INT: return "0";
                case Type.LONG: return "0L";
                case Type.FLOAT: return "0.0F";
                case Type.DOUBLE: return "0.0D";
                default: return "null";
            }
        }

        String literal(Object v, Type t) {
            if (v instanceof String) return quote((String) v);
            if (v instanceof Integer) {
                int i = (Integer) v;
                switch (t.getSort()) {
                    case Type.BOOLEAN: return i != 0 ? "true" : "false";
                    case Type.CHAR: return "(char) " + i;
                    case Type.BYTE: return "(byte) " + i;
                    case Type.SHORT: return "(short) " + i;
                    default: return i == Integer.MIN_VALUE ? "java.lang.Integer.MIN_VALUE" : Integer.toString(i);
                }
            }
            if (v instanceof Long) { long l = (Long) v; return l == Long.MIN_VALUE ? "java.lang.Long.MIN_VALUE" : l + "L"; }
            if (v instanceof Float) {
                float f = (Float) v;
                // constant expressions only: these also have to work as annotation element defaults, where a
                // method call is not allowed. Float.toString and Double.toString are exact - they print the
                // shortest decimal that reads back as the same value - so nothing is lost.
                if (Float.isNaN(f)) return "(0.0F / 0.0F)";
                if (Float.isInfinite(f)) return f > 0 ? "(1.0F / 0.0F)" : "(-1.0F / 0.0F)";
                if (f == 0 && 1 / f < 0) return "(-0.0F)";
                return Float.toString(f) + "F";
            }
            if (v instanceof Double) {
                double d = (Double) v;
                if (Double.isNaN(d)) return "(0.0D / 0.0D)";
                if (Double.isInfinite(d)) return d > 0 ? "(1.0D / 0.0D)" : "(-1.0D / 0.0D)";
                if (d == 0 && 1 / d < 0) return "(-0.0D)";
                return Double.toString(d) + "D";
            }
            return "null";
        }

        static String quote(String s) {
            StringBuilder b = new StringBuilder("\"");
            for (char c : s.toCharArray()) {
                switch (c) {
                    case '"': b.append("\\\""); break;
                    case '\\': b.append("\\\\"); break;
                    case '\n': b.append("\\n"); break;
                    case '\r': b.append("\\r"); break;
                    case '\t': b.append("\\t"); break;
                    default:
                        if (c < 0x20 || c > 0x7e) b.append(String.format("\\u%04x", (int) c));
                        else b.append(c);
                }
            }
            return b.append('"').toString();
        }

        // ---- annotations: the runtime-visible ones FML reads, and the defaults of annotation elements

        void annotations(StringBuilder b, List<AnnotationNode> as, String ind, boolean onAnnotationType) {
            if (as == null) return;
            for (AnnotationNode a : as) {
                String t = Type.getType(a.desc).getInternalName();
                // Retention and Target decide whether FML can see an annotation at all; keep them exactly
                if (!t.equals("java/lang/annotation/Retention") && !t.equals("java/lang/annotation/Target")
                    && !t.equals("java/lang/annotation/Inherited") && !t.equals("java/lang/annotation/Documented")) continue;
                b.append(ind).append('@').append(t.replace('/', '.'));
                if (a.values != null && !a.values.isEmpty()) {
                    b.append('(');
                    for (int i = 0; i < a.values.size(); i += 2) {
                        if (i > 0) b.append(", ");
                        b.append(a.values.get(i)).append(" = ").append(annValue(a.values.get(i + 1), null));
                    }
                    b.append(')');
                }
                b.append('\n');
            }
        }

        String annValue(Object v, Type expected) {
            if (v instanceof String[]) {                    // an enum constant: {descriptor, name}
                String[] e = (String[]) v;
                String owner = Type.getType(e[0]).getInternalName();
                m.need(owner);
                return m.javaName(owner) + "." + e[1];
            }
            if (v instanceof Type) return typeName((Type) v) + ".class";
            if (v instanceof AnnotationNode) {
                AnnotationNode a = (AnnotationNode) v;
                String owner = Type.getType(a.desc).getInternalName();
                m.need(owner);
                StringBuilder b = new StringBuilder("@").append(m.javaName(owner));
                if (a.values != null && !a.values.isEmpty()) {
                    b.append('(');
                    for (int i = 0; i < a.values.size(); i += 2) {
                        if (i > 0) b.append(", ");
                        b.append(a.values.get(i)).append(" = ").append(annValue(a.values.get(i + 1), null));
                    }
                    b.append(')');
                }
                return b.toString();
            }
            if (v instanceof List) {
                List<?> l = (List<?>) v;
                Type el = expected != null && expected.getSort() == Type.ARRAY ? expected.getElementType() : null;
                List<String> parts = new ArrayList<>();
                for (Object o : l) parts.add(annValue(o, el));
                return "{" + String.join(", ", parts) + "}";
            }
            if (v instanceof String) return quote((String) v);
            if (v instanceof Boolean) return v.toString();
            if (v instanceof Character) return "(char) " + (int) (Character) v;
            if (v instanceof Byte) return "(byte) " + v;
            if (v instanceof Short) return "(short) " + v;
            if (v instanceof Long) return v + "L";
            if (v instanceof Float) return literal(v, Type.FLOAT_TYPE);
            if (v instanceof Double) return literal(v, Type.DOUBLE_TYPE);
            if (v instanceof Integer && expected != null) return literal(v, expected);
            return String.valueOf(v);
        }

        // ---- merging with a hand-written class

        /* The hand-written file, with every member it lacks inserted before the closing brace of the class that
         * lacks it - the top-level class and each nested class it declares - and every nested class it does not
         * declare appended whole. Insertion runs from the end of the file backwards so offsets stay valid. */
        String merge(ClassNode cn) throws IOException {
            Path file = hw.fileOf.get(cn.name);
            String text = new String(Files.readAllBytes(file), StandardCharsets.UTF_8);
            TreeMap<Integer, String> inserts = new TreeMap<>();
            collectInserts(cn, inserts, true);
            StringBuilder b = new StringBuilder(text);
            for (Map.Entry<Integer, String> e : inserts.descendingMap().entrySet()) {
                if (e.getValue().isEmpty()) continue;
                b.insert(e.getKey(), "\n    // ---- generated by java/tools/ShimGen.java: members this class does not wire yet\n" + e.getValue());
            }
            return b.toString();
        }

        void collectInserts(ClassNode cn, TreeMap<Integer, String> inserts, boolean top) {
            classesTotal++;
            classesHand++;
            Integer end = hw.bodyEnd.get(cn.name);
            if (end == null) return;
            boolean itf = (cn.access & Opcodes.ACC_INTERFACE) != 0;
            boolean ann = (cn.access & Opcodes.ACC_ANNOTATION) != 0;
            boolean en = (cn.access & Opcodes.ACC_ENUM) != 0 && "java/lang/Enum".equals(cn.superName);
            StringBuilder b = new StringBuilder();
            // an enum's constant list has to be closed before any member follows it; a second ';' where the
            // hand-written enum already has one is an empty declaration, which Java allows
            if (en) b.append("    ;\n");
            members(b, cn, "    ", itf, ann, en, cn.name);
            Set<String> declaredNested = hw.nestedTypes.getOrDefault(cn.name, Collections.emptySet());
            for (String inner : m.nested.getOrDefault(cn.name, Collections.emptyList())) {
                ClassNode ic = m.classes.get(inner);
                if (ic == null) continue;
                if (declaredNested.contains(m.simpleName.get(inner))) collectInserts(ic, inserts, false);
                else { b.append('\n'); classDecl(b, ic, "    ", true); }
            }
            inserts.merge(end, b.toString(), String::concat);
        }

        // ---- the coverage report

        void report(Path p) throws IOException {
            StringBuilder b = new StringBuilder();
            b.append("Forge API shim coverage (java/tools/ShimGen.java)\n\n");
            b.append(String.format("classes  %6d   hand-written %6d   generated %6d%n", classesTotal, classesHand, classesGen));
            b.append(String.format("members  %6d   hand-written %6d   generated %6d%n", membersTotal, membersHand, membersGen));
            b.append(String.format("placeholder types (named by a signature, found in no library): %d%n", m.placeholders.size()));
            for (String s : m.placeholders) b.append("  ").append(s.replace('/', '.')).append('\n');
            Files.write(p, b.toString().getBytes(StandardCharsets.UTF_8));
        }
    }

    static final Set<String> KEYWORDS = new HashSet<>(Arrays.asList(
        "abstract", "assert", "boolean", "break", "byte", "case", "catch", "char", "class", "const", "continue",
        "default", "do", "double", "else", "enum", "extends", "final", "finally", "float", "for", "goto", "if",
        "implements", "import", "instanceof", "int", "interface", "long", "native", "new", "package", "private",
        "protected", "public", "return", "short", "static", "strictfp", "super", "switch", "synchronized", "this",
        "throw", "throws", "transient", "try", "void", "volatile", "while", "true", "false", "null", "var", "_"));

    // ------------------------------------------------------------------ generic signatures

    /* A class's type parameters and generic supertypes, from its Signature attribute when there is one. */
    static class ClassSig {
        String typeParams = "";
        String superType;
        List<String> interfaces = new ArrayList<>();

        static ClassSig parse(ClassNode cn, Model m) {
            ClassSig cs = new ClassSig();
            // the raw interface list says which types are interfaces, whatever the signature spells them as
            for (String i : cn.interfaces) m.interfaceUse.add(i);
            if (cn.signature != null) {
                ClassSigVisitor v = new ClassSigVisitor(m);
                new SignatureReader(cn.signature).accept(v);
                cs.typeParams = v.typeParams();
                cs.superType = v.superType;
                cs.interfaces = v.interfaces;
            } else {
                if (cn.superName != null) { m.need(cn.superName); cs.superType = m.javaName(cn.superName); }
                for (String i : cn.interfaces) { m.need(i); cs.interfaces.add(m.javaName(i)); }
                Integer ar = m.genericArity.get(cn.name);        // see Model.countGenerics
                if (ar != null && ar > 0) {
                    StringBuilder t = new StringBuilder("<");
                    for (int i = 0; i < ar; i++) t.append(i > 0 ? ", " : "").append("T").append(i);
                    t.append('>');
                    cs.typeParams = t.toString();
                    // A generic supertype of the same arity gets the same parameters (IObjectIntIterable<T0> extends
                    // Iterable<T0>): left raw, a class implementing both it and Iterable<V> would inherit Iterable
                    // twice with different arguments.
                    String args = t.toString().replaceAll("<", "<").trim();
                    if (cs.superType != null && m.arityOf(cn.superName) == ar) cs.superType += args;
                    for (int i = 0; i < cs.interfaces.size(); i++)
                        if (m.arityOf(cn.interfaces.get(i)) == ar) cs.interfaces.set(i, cs.interfaces.get(i) + args);
                }
            }
            return cs;
        }
    }

    static class MethodSig {
        String typeParams = "";
        String ret;
        List<String> params = new ArrayList<>();
        boolean fromDescriptor;

        static MethodSig parse(MethodNode mn, Emitter em) {
            MethodSig ms = new MethodSig();
            Type[] at = Type.getArgumentTypes(mn.desc);
            if (mn.signature != null) {
                MethodSigVisitor v = new MethodSigVisitor(em.m);
                try {
                    new SignatureReader(mn.signature).accept(v);
                    ms.typeParams = v.typeParams();
                    ms.ret = v.ret.toString();
                    for (TypePrinter p : v.params) ms.params.add(p.toString());
                } catch (RuntimeException e) {
                    ms.params.clear();
                }
                // javac leaves synthetic parameters (an inner class's outer instance, an enum's name and ordinal)
                // out of the signature; if the counts disagree the descriptor is the one to trust
                if (ms.params.size() != at.length && !mn.name.equals("<init>")) ms.params.clear();
                if (mn.name.equals("<init>") && ms.params.size() != at.length) {
                    // keep the signature's view (it already omits the outer instance)
                    if (ms.params.size() > at.length) ms.params.clear();
                }
            }
            if (ms.params.isEmpty() && at.length > 0 || ms.ret == null) {
                ms.params.clear();
                ms.fromDescriptor = true;
                for (Type t : at) ms.params.add(em.typeName(t));
                ms.ret = em.typeName(Type.getReturnType(mn.desc));
                if (mn.signature != null && ms.typeParams.isEmpty()) ms.typeParams = "";
            }
            return ms;
        }
    }

    /* Prints one Java type from a signature visit. */
    static class TypePrinter extends SignatureVisitor {
        final Model m;
        final StringBuilder b = new StringBuilder();
        int arrayDims;
        boolean inArgs;
        final Deque<Integer> argCount = new ArrayDeque<>();
        String pendingSimpleInner;
        TypePrinter(Emitter em) { this(em.m); }
        TypePrinter(Model m) { super(ASM_API); this.m = m; }

        @Override public void visitBaseType(char d) {
            b.append(Type.getType(String.valueOf(d)).getClassName());
            dims();
        }
        @Override public void visitTypeVariable(String name) { b.append(name); dims(); }
        @Override public SignatureVisitor visitArrayType() { arrayDims++; return this; }
        String currentOuter;
        @Override public void visitClassType(String name) {
            m.need(name);
            currentOuter = name;
            b.append(m.javaName(name));
            argCount.push(0);
        }
        @Override public void visitInnerClassType(String name) {
            closeArgs();
            currentOuter = currentOuter + "$" + name;
            m.need(currentOuter);
            b.setLength(b.length());       // Outer<..>.Inner: Java needs the qualified spelling of the inner type
            // simplest faithful form: drop the outer's type arguments and name the inner type fully
            int lt = lastTypeStart();
            b.setLength(lt);
            b.append(m.javaName(currentOuter));
            argCount.push(0);
        }
        int typeStart = -1;
        int lastTypeStart() { return typeStart >= 0 ? typeStart : 0; }
        @Override public void visitTypeArgument() {
            int n = argCount.pop();
            b.append(n == 0 ? "<" : ", ").append('?');
            argCount.push(n + 1);
        }
        @Override public SignatureVisitor visitTypeArgument(char wildcard) {
            int n = argCount.pop();
            b.append(n == 0 ? "<" : ", ");
            argCount.push(n + 1);
            if (wildcard == SignatureVisitor.EXTENDS) b.append("? extends ");
            else if (wildcard == SignatureVisitor.SUPER) b.append("? super ");
            TypePrinter self = this;
            return new TypePrinter(m) {
                @Override public void visitEnd() { super.visitEnd(); self.b.append(this.b); }
                @Override public void visitBaseType(char d) { super.visitBaseType(d); self.b.append(this.b); this.b.setLength(0); }
                @Override public void visitTypeVariable(String name) { super.visitTypeVariable(name); self.b.append(this.b); this.b.setLength(0); }
            };
        }
        @Override public void visitEnd() { closeArgs(); dims(); }
        void closeArgs() {
            if (argCount.isEmpty()) return;
            int n = argCount.pop();
            if (n > 0) b.append('>');
        }
        void dims() { for (; arrayDims > 0; arrayDims--) b.append("[]"); }
        @Override public String toString() { return b.toString(); }
    }

    static class ClassSigVisitor extends SignatureVisitor {
        final Model m;
        final List<String> tparams = new ArrayList<>();
        final List<List<TypePrinter>> bounds = new ArrayList<>();
        String superType;
        List<String> interfaces = new ArrayList<>();
        TypePrinter superP;
        final List<TypePrinter> itfP = new ArrayList<>();
        ClassSigVisitor(Model m) { super(ASM_API); this.m = m; }
        @Override public void visitFormalTypeParameter(String name) { tparams.add(name); bounds.add(new ArrayList<>()); }
        @Override public SignatureVisitor visitClassBound() { TypePrinter p = new TypePrinter(m); bounds.get(bounds.size() - 1).add(p); return p; }
        @Override public SignatureVisitor visitInterfaceBound() { return visitClassBound(); }
        @Override public SignatureVisitor visitSuperclass() {
            superP = new TypePrinter(m) { @Override public void visitEnd() { super.visitEnd(); superType = toString(); } };
            return superP;
        }
        @Override public SignatureVisitor visitInterface() {
            TypePrinter p = new TypePrinter(m) { @Override public void visitEnd() { super.visitEnd(); interfaces.add(toString()); } };
            itfP.add(p);
            return p;
        }
        String typeParams() { return formatTypeParams(tparams, bounds); }
    }

    static class MethodSigVisitor extends SignatureVisitor {
        final Model m;
        final List<String> tparams = new ArrayList<>();
        final List<List<TypePrinter>> bounds = new ArrayList<>();
        final List<TypePrinter> params = new ArrayList<>();
        TypePrinter ret;
        MethodSigVisitor(Model m) { super(ASM_API); this.m = m; }
        @Override public void visitFormalTypeParameter(String name) { tparams.add(name); bounds.add(new ArrayList<>()); }
        @Override public SignatureVisitor visitClassBound() { TypePrinter p = new TypePrinter(m); bounds.get(bounds.size() - 1).add(p); return p; }
        @Override public SignatureVisitor visitInterfaceBound() { return visitClassBound(); }
        @Override public SignatureVisitor visitParameterType() { TypePrinter p = new TypePrinter(m); params.add(p); return p; }
        @Override public SignatureVisitor visitReturnType() { ret = new TypePrinter(m); return ret; }
        @Override public SignatureVisitor visitExceptionType() { return new TypePrinter(m); }
        String typeParams() { return formatTypeParams(tparams, bounds); }
    }

    static String formatTypeParams(List<String> names, List<List<TypePrinter>> bounds) {
        if (names.isEmpty()) return "";
        StringBuilder b = new StringBuilder("<");
        for (int i = 0; i < names.size(); i++) {
            if (i > 0) b.append(", ");
            b.append(names.get(i));
            List<TypePrinter> bs = bounds.get(i);
            List<String> real = new ArrayList<>();
            for (TypePrinter p : bs) { String s = p.toString(); if (!s.isEmpty() && !s.equals("java.lang.Object")) real.add(s); }
            if (!real.isEmpty()) b.append(" extends ").append(String.join(" & ", real));
        }
        return b.append('>').toString();
    }
}

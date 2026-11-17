/* Models - a Forge mod's textures and models for the engine's renderer (src/mods_models.c, src/forge/forge_ext.c).
 *
 * The engine builds the block atlas and bakes the blockstate / model JSON it can read; this adds what only the mod's
 * code knows, at the points Forge's own client does it:
 *
 *   sprites  TextureStitchEvent.Pre: the sprites the mods register on the TextureMap go into the engine's stitch -
 *            by name (a png the engine loads like any other) or, for a sprite with its own loader (cut from a
 *            sheet, drawn in code), with the pixels its load() produced.
 *   atlas    each sprite is told where it landed (initSprite with the engine's atlas size and position), so its
 *            UVs - and every quad a mod bakes with it - are the engine's; then TextureStitchEvent.Post.
 *   bake     ModelBakeEvent on a fresh model registry; then every mod block's states and every mod item are looked
 *            up in it the way ModelManager / ItemModelMesher would (the mod's state mapper or the default one, the
 *            item's custom model locations or mesh definition) and the quads of what is found go to the engine.
 *            A block whose model follows its actual or extended state (getActualState / getExtendedState
 *            overridden) is dynamic: the engine asks for it per position (resolve), on the game thread.
 *
 * A block or item the registry has nothing for keeps whatever the engine made of its JSON. */
package slopcraft.forge.client;

import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

import net.minecraft.block.Block;
import net.minecraft.block.state.IBlockState;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.ItemMeshDefinition;
import net.minecraft.client.renderer.block.model.BakedQuad;
import net.minecraft.client.renderer.block.model.IBakedModel;
import net.minecraft.client.renderer.block.model.ItemCameraTransforms;
import net.minecraft.client.renderer.block.model.ItemTransformVec3f;
import net.minecraft.client.renderer.block.model.ModelResourceLocation;
import net.minecraft.client.renderer.block.statemap.DefaultStateMapper;
import net.minecraft.client.renderer.block.statemap.IStateMapper;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.client.renderer.texture.TextureMap;
import net.minecraft.client.renderer.vertex.VertexFormat;
import net.minecraft.creativetab.CreativeTabs;
import net.minecraft.item.Item;
import net.minecraft.item.ItemBlock;
import net.minecraft.item.ItemStack;
import net.minecraft.util.EnumFacing;
import net.minecraft.util.NonNullList;
import net.minecraft.util.ResourceLocation;
import net.minecraft.util.math.BlockPos;
import net.minecraft.util.math.MathHelper;
import net.minecraft.util.registry.IRegistry;
import net.minecraft.util.registry.RegistrySimple;
import net.minecraft.world.World;
import net.minecraftforge.client.event.ModelBakeEvent;
import net.minecraftforge.client.event.TextureStitchEvent;
import net.minecraftforge.client.model.ModelLoader;
import net.minecraftforge.common.MinecraftForge;
import net.minecraftforge.fml.common.ProgressManager;
import net.minecraftforge.fml.common.registry.ForgeRegistries;
import slopcraft.forge.Host;
import slopcraft.forge.Peers;
import slopcraft.forge.Registrar;
import slopcraft.forge.Reflect;

public final class Models {
    private Models() {}

    static volatile boolean wired;
    private static final boolean TRACE = Boolean.getBoolean("slopcraft.forge.traceModels");

    static native void nSprite(String name, int w, int h, int frames, int frametime, byte[] rgba);
    static native int[] nSpriteRect(String name);
    static native int nFindSprite(String name);
    static native void nBlockState(int block, int index, float[] quads, int count, boolean ao, int particle);
    static native void nBlockMeta(int block, int meta, int index, boolean dynamic);
    static native void nItem(int item, int damage, float[] quads, int count, boolean gui3d, int particle, float[] display, boolean[] hasDisplay);
    static native void nPosition(int x, int y, int z, float[] quads, int count, boolean ao, int particle);
    static native void nBlockTint(int block, int meta, int tint, int color);
    static native void nItemTint(int item, int damage, int tint, int color);
    static native void nColorHandler(int kind, int id, boolean positional);
    static native int nVanillaItemColor(int item, int damage, byte[] tag, int tint);

    /** ItemColors.init's handlers (net.minecraft.client.renderer.color.ItemColors): the engine's own colour for the
     *  stack, which render_colors.c works out as vanilla's lambdas do */
    public static int vanillaItemColor(ItemStack st, int tint) {
        if (st == null || st.isEmpty()) return -1;
        int id = Registrar.engineItemId(st.getItem());
        if (id <= 0) return -1;
        net.minecraft.nbt.NBTTagCompound tag = st.getTagCompound();
        return nVanillaItemColor(id, st.getMetadata(), tag == null ? null : slopcraft.forge.Tiles.bytes(tag), tint);
    }
    static native void nItemBuiltin(int item, int damage);
    static native void nPositionTints(int x, int y, int z, int[] tints);
    static native void nPositionTintsOnly(int[] xyz, int[] tints, int n);

    private static TextureMap textureMap;
    private static IRegistry<ModelResourceLocation, IBakedModel> registry = new RegistrySimple<>();
    private static net.minecraft.client.renderer.block.model.ModelManager modelManager;

    public static synchronized TextureMap textureMap() {
        if (textureMap == null) textureMap = new TextureMap("textures");
        return textureMap;
    }

    public static IRegistry<ModelResourceLocation, IBakedModel> registry() { return registry; }

    /** Minecraft.getModelManager(): vanilla's (real) ModelManager over this registry and atlas */
    public static synchronized net.minecraft.client.renderer.block.model.ModelManager modelManager() {
        if (modelManager == null) {
            modelManager = Reflect.allocate(net.minecraft.client.renderer.block.model.ModelManager.class);
            setByType(modelManager, IRegistry.class, registry);
            setByType(modelManager, TextureMap.class, textureMap());
            setByType(modelManager, IBakedModel.class, missingModel());
        }
        return modelManager;
    }

    private static IBakedModel missing;

    /** ModelManager.getMissingModel: nothing drawn, the missing sprite for particles */
    static synchronized IBakedModel missingModel() {
        if (missing == null) missing = new IBakedModel() {
            public List<BakedQuad> getQuads(IBlockState state, EnumFacing side, long rand) { return java.util.Collections.emptyList(); }
            public boolean isAmbientOcclusion() { return false; }
            public boolean isGui3d() { return false; }
            public boolean isBuiltInRenderer() { return false; }
            public TextureAtlasSprite getParticleTexture() { return textureMap().getMissingSprite(); }
            public ItemCameraTransforms getItemCameraTransforms() { return ItemCameraTransforms.DEFAULT; }
            public net.minecraft.client.renderer.block.model.ItemOverrideList getOverrides() { return net.minecraft.client.renderer.block.model.ItemOverrideList.NONE; }
        };
        return missing;
    }

    private static void setByType(Object o, Class<?> type, Object value) {
        for (java.lang.reflect.Field f : o.getClass().getDeclaredFields()) {
            if (java.lang.reflect.Modifier.isStatic(f.getModifiers()) || !f.getType().isAssignableFrom(type)) continue;
            try { Reflect.setField(f, o, value); } catch (IllegalAccessException e) { Host.log(1, "forge: " + e); }
        }
    }

    /* ------------------------------------------------------------------ names: ResourceLocation -> the engine's */

    /** "ic2:blocks/foo" -> "blocks/ic2/foo", as the engine names a sprite (model.c norm_loc) */
    static String engineName(String loc) {
        String s = loc;
        if (s.startsWith("minecraft:")) s = s.substring(10);
        else {
            int c = s.indexOf(':');
            if (c > 0) {
                String ns = s.substring(0, c), path = s.substring(c + 1);
                int slash = path.indexOf('/');
                s = slash > 0 ? path.substring(0, slash) + "/" + ns + "/" + path.substring(slash + 1) : ns + "/" + path;
            }
        }
        return s.toLowerCase(java.util.Locale.ROOT);
    }

    /* ------------------------------------------------------------------ the engine's calls (forge_ext.c) */

    private static boolean colormaps;

    /** vanilla's grass and foliage colour maps (GrassColorReloadListener, FoliageColorReloadListener): what
     *  Biome.getGrassColorAtPos and getFoliageColorAtPos read on the Java side, from the engine's textures */
    public static synchronized void loadColormaps() {
        if (colormaps) return;
        try {
            int[] g = colormap("textures/colormap/grass.png"), f = colormap("textures/colormap/foliage.png");
            if (g != null) net.minecraft.world.ColorizerGrass.setGrassBiomeColorizer(g);
            if (f != null) net.minecraft.world.ColorizerFoliage.setFoliageBiomeColorizer(f);
            colormaps = g != null && f != null;   // else again when the engine's assets are there
        } catch (Throwable t) {
            colormaps = true;
            Host.log(1, "forge: the colour maps: " + t);
        }
    }

    private static int[] colormap(String path) throws java.io.IOException {
        byte[] b = slopcraft.forge.NativeBridge.assetRead("minecraft", path);
        if (b == null) return null;
        java.awt.image.BufferedImage img = javax.imageio.ImageIO.read(new java.io.ByteArrayInputStream(b));
        if (img == null) return null;
        int w = img.getWidth(), h = img.getHeight();
        return img.getRGB(0, 0, w, h, null, 0, w);
    }

    /** Under Forge the models are baked during Minecraft.init's resource reload, between preInit and init, and from then
     *  on ModelLoader.VanillaLoader has a loader - which a mod's handler of a stitch event in init may ask for: JEI
     *  stitches its own sheet in init, and CodeChicken Lib's blockstate loader reaches for the loader at every stitch
     *  (VanillaLoader.getLoader, its block model shapes, its resource manager). The layer loads the models after
     *  postInit (sprites, bake), and the loader is made again there; this only puts one in place at Forge's time.
     *  Called by ModLoader once ModelRegistryEvent has gone out. */
    public static void earlyLoader() {
        try {
            new ModelLoader(Minecraft.getMinecraft().getResourceManager(), textureMap(),
                            new net.minecraft.client.renderer.BlockModelShapes(modelManager())).sc_registerVariantNames();
        } catch (Throwable t) {
            Host.log(1, "forge: the model loader: " + t);
        }
    }

    static void sprites() {
        loadColormaps();
        TextureMap map = textureMap();
        map.sc_clear();
        // ModelLoader.setupModelRegistry: the loader is made first, and the stitch event fires inside it - a mod's
        // handler of the event may reach for it (CodeChicken Lib's blockstate loader: VanillaLoader.getLoader, its
        // block model shapes and their state mapper, its resource manager)
        ModelLoader loader;
        try {
            loader = new ModelLoader(Minecraft.getMinecraft().getResourceManager(), map,
                                     new net.minecraft.client.renderer.BlockModelShapes(modelManager()));
            loader.sc_registerVariantNames();
        } catch (Throwable t) {
            Host.log(1, "forge: the mods' model JSON cannot be loaded: " + t);
            Host.logThrowable(t);
            loader = null;
        }
        post(new TextureStitchEvent.Pre(map));
        if (loader != null) loadJson(map, loader);
        net.minecraft.client.resources.IResourceManager rm = Minecraft.getMinecraft().getResourceManager();
        java.util.Set<TextureAtlasSprite> loaded = new java.util.HashSet<>();
        for (Map.Entry<String, TextureAtlasSprite> e : new ArrayList<>(map.sc_registered().entrySet())) {
            TextureAtlasSprite s = e.getValue();
            ResourceLocation loc = new ResourceLocation(s.getIconName());
            String name = engineName(loc.toString());
            try {
                if (s.hasCustomLoader(rm, loc)) {
                    loadCustom(map, rm, s, loaded, 0);
                    byte[] px = pixels(s);
                    if (TRACE) Host.log(0, "models: sprite " + name + " " + s.getIconWidth() + "x" + s.getIconHeight() + " x" + s.getFrameCount()
                                           + (px == null ? " (no pixels)" : String.format(" first %02x%02x%02x%02x mid %02x%02x%02x%02x", px[0], px[1], px[2], px[3],
                                              px[px.length / 2], px[px.length / 2 + 1], px[px.length / 2 + 2], px[px.length / 2 + 3])));
                    if (px != null) {
                        nSprite(name, s.getIconWidth(), s.getIconHeight(), s.getFrameCount(), frameTime(s), px);
                        continue;
                    }
                }
            } catch (Throwable t) {
                Host.log(1, "forge: sprite " + loc + " would not load: " + t);
                if (TRACE) Host.logThrowable(t);
            }
            nSprite(name, 0, 0, 0, 0, null);
        }
    }

    /** TextureMap.loadTexture for a sprite with its own loader, as Forge's does it: the sprites it depends on
     *  (getDependencies - Twilight Forest's molten metals are made from lava's frames) are registered and loaded
     *  first, with their pixels, and load() gets them from the map's registered sprites */
    private static void loadCustom(TextureMap map, net.minecraft.client.resources.IResourceManager rm, TextureAtlasSprite s,
                                   java.util.Set<TextureAtlasSprite> loaded, int depth) throws java.io.IOException {
        if (!loaded.add(s) || depth > 8) return;
        ResourceLocation loc = new ResourceLocation(s.getIconName());
        for (ResourceLocation dep : s.getDependencies()) {
            TextureAtlasSprite d = map.getTextureExtry(dep.toString());
            if (d == null) d = map.registerSprite(dep);
            if (d.hasCustomLoader(rm, dep)) loadCustom(map, rm, d, loaded, depth + 1);
            else if (loaded.add(d) && d.getFrameCount() == 0) loadFrames(rm, d);
        }
        s.load(rm, loc, l -> map.getTextureExtry(l.toString()));
    }

    /** TextureMap.loadTexture for a plain sprite: its png (and its animation) read into its frames */
    private static void loadFrames(net.minecraft.client.resources.IResourceManager rm, TextureAtlasSprite d) throws java.io.IOException {
        ResourceLocation loc = new ResourceLocation(d.getIconName());
        ResourceLocation file = new ResourceLocation(loc.getNamespace(), "textures/" + loc.getPath() + ".png");
        net.minecraft.client.resources.IResource r = rm.getResource(file);
        java.awt.image.BufferedImage img;
        try (java.io.InputStream in = r.getInputStream()) { img = javax.imageio.ImageIO.read(in); }
        if (img == null) throw new java.io.IOException("not an image: " + file);
        boolean animated = r.getMetadata("animation") != null;
        // TextureAtlasSprite.loadSprite(PngSizeInfo, animated): an animation's frames are square
        d.setIconWidth(img.getWidth());
        d.setIconHeight(animated ? img.getWidth() : img.getHeight());
        d.loadSpriteFrames(rm.getResource(file), 1);
    }

    /** the ticks each frame of a sprite's animation shows for (AnimationMetadataSection.getFrameTime), 1 without one */
    private static int frameTime(TextureAtlasSprite s) {
        try {
            for (java.lang.reflect.Field f : TextureAtlasSprite.class.getDeclaredFields()) {
                if (f.getType() != net.minecraft.client.resources.data.AnimationMetadataSection.class) continue;
                f.setAccessible(true);
                net.minecraft.client.resources.data.AnimationMetadataSection a = (net.minecraft.client.resources.data.AnimationMetadataSection) f.get(s);
                return a == null ? 1 : Math.max(1, a.getFrameTime());
            }
        } catch (Throwable t) { /* the default */ }
        return 1;
    }

    /** a sprite's frames (mip level 0 of each), stacked vertically, as RGBA bytes */
    private static byte[] pixels(TextureAtlasSprite s) {
        int w = s.getIconWidth(), h = s.getIconHeight(), n = s.getFrameCount();
        if (w <= 0 || h <= 0 || n <= 0) return null;
        byte[] out = new byte[w * h * 4 * n];
        for (int f = 0; f < n; f++) {
            int[][] data = s.getFrameTextureData(f);
            if (data == null || data.length == 0 || data[0] == null || data[0].length < w * h) return null;
            int[] argb = data[0];
            for (int i = 0; i < w * h; i++) {
                int p = argb[i], o = (f * w * h + i) * 4;
                out[o] = (byte) (p >> 16); out[o + 1] = (byte) (p >> 8); out[o + 2] = (byte) p; out[o + 3] = (byte) (p >>> 24);
            }
        }
        return out;
    }

    static void atlas() {
        TextureMap map = textureMap();
        for (TextureAtlasSprite s : new ArrayList<>(map.sc_registered().values())) place(map, s);
        place(map, map.getMissingSprite());
        post(new TextureStitchEvent.Post(map));
    }

    /** a sprite the engine's atlas has (a vanilla texture) that no mod registered: where it is, as a sprite */
    public static TextureAtlasSprite engineSprite(String name) {
        if (!wired) return null;
        int[] r = nSpriteRect(engineName(name));
        if (r == null) return null;
        TextureAtlasSprite s = new TextureAtlasSprite(new ResourceLocation(name).toString()) {};
        s.setIconWidth(r[2]);
        s.setIconHeight(r[3]);
        s.initSprite(r[4], r[5], r[0], r[1], false);
        return s;
    }

    private static void place(TextureMap map, TextureAtlasSprite s) {
        String name = s.getIconName().equals("missingno") ? "missingno" : engineName(s.getIconName());
        int[] r = nSpriteRect(name);
        if (r == null) return;
        // [x, y, w, h, atlas w, atlas h]
        if (s.getIconWidth() == 0) { s.setIconWidth(r[2]); s.setIconHeight(r[3]); }
        s.initSprite(r[4], r[5], r[0], r[1], false);
        map.sc_uploaded(s.getIconName(), s);
    }

    private static volatile boolean baked;
    /** true once the engine has baked the models: a resource reload asked for after that is a whole one */
    public static boolean sc_baked() { return baked; }

    static void bake() {
        baked = true;
        registry = new RegistrySimple<>();
        if (modelManager != null) setByType(modelManager, IRegistry.class, registry);
        ModelLoader loader = jsonLoader != null ? jsonLoader : new ModelLoader(Minecraft.getMinecraft().getResourceManager(), textureMap(), null);
        jsonLoader = null;
        bakeJson(loader);
        java.util.Map<ModelResourceLocation, IBakedModel> before = new HashMap<>();
        for (ModelResourceLocation k : registry.getKeys()) before.put(k, registry.getObject(k));
        post(new ModelBakeEvent(modelManager(), registry, loader));
        MOD_BAKED.clear();
        for (ModelResourceLocation k : registry.getKeys()) if (before.get(k) != registry.getObject(k)) MOD_BAKED.add(k);
        try { reportJson(loader); } catch (Throwable t) { /* only a report */ }
        // the rest of the resource reload: the mods' own listeners, which vanilla calls after ModelManager's bake (a
        // mod that builds its quads there - IC2 - has them only now)
        SCResourceManager.reloadAll();
        int blocks = 0, items = 0;
        BUILTIN.clear();
        blockTints();
        for (Block b : ForgeRegistries.BLOCKS.getValuesCollection()) {
            // a Lua mod's block or item (Registrar.engineThings) is the engine's to draw
            if (b.getRegistryName() == null || b.getRegistryName().getNamespace().equals("minecraft") || Registrar.isEngineThing(b)) continue;
            try { if (bakeBlock(b)) blocks++; } catch (Throwable t) { Host.log(1, "forge: models of " + b.getRegistryName() + ": " + t); }
        }
        for (Item it : ForgeRegistries.ITEMS.getValuesCollection()) {
            if (it.getRegistryName() == null || it.getRegistryName().getNamespace().equals("minecraft") || Registrar.isEngineThing(it)) continue;
            try { items += bakeItem(it); } catch (Throwable t) { Host.log(1, "forge: models of " + it.getRegistryName() + ": " + t); }
        }
        if (blocks + items > 0) Host.log(0, "forge: the mods' own models: " + blocks + " block(s), " + items + " item model(s)");
        tints();
    }

    /* ---- the mods' block colour handlers (BlockColors). Each state and tint index is asked three times: with no
     * world, and at two places of a probe world whose every biome answers with marker colours. A handler that gives
     * the biome's grass, foliage or water colour (BiomeColorHelper, Biome.getFoliageColorAtPos - leaves and grass)
     * is the engine's biome colour at each position, as vanilla's own leaves are; one that answers the same wherever
     * it is asked is that colour (IndustrialCraft's rubber leaves: the birch foliage colour); one that answers
     * differently by position (Twilight Forest's rainbow and magic leaves) is asked per position, as a block with a
     * dynamic model is (resolve). */
    private static final int PROBE_GRASS = 0x0A1B2C, PROBE_FOLIAGE = 0x0D2E3F, PROBE_WATER = 0x1A2B3D;
    private static final int TINT_BIOME = 0x01000000;
    private static final java.util.Set<Block> POSITIONAL_TINT = new java.util.HashSet<>();
    private static net.minecraft.world.biome.Biome probeBiome;

    private static final class ProbeWorld implements net.minecraft.world.IBlockAccess {
        final IBlockState state;
        final BlockPos at;
        ProbeWorld(IBlockState state, BlockPos at) { this.state = state; this.at = at; }
        public net.minecraft.tileentity.TileEntity getTileEntity(BlockPos pos) { return null; }
        public int getCombinedLight(BlockPos pos, int lightValue) { return 15 << 20 | lightValue << 4; }
        public IBlockState getBlockState(BlockPos pos) { return pos.equals(at) ? state : net.minecraft.init.Blocks.AIR.getDefaultState(); }
        public boolean isAirBlock(BlockPos pos) { return !pos.equals(at); }
        public net.minecraft.world.biome.Biome getBiome(BlockPos pos) { return probeBiome; }
        public int getStrongPower(BlockPos pos, EnumFacing direction) { return 0; }
        public net.minecraft.world.WorldType getWorldType() { return net.minecraft.world.WorldType.DEFAULT; }
        public boolean isSideSolid(BlockPos pos, EnumFacing side, boolean _default) { return _default; }
    }

    private static Integer ask(net.minecraft.client.renderer.color.IBlockColor h, IBlockState s, net.minecraft.world.IBlockAccess w, BlockPos pos, int tint) {
        try { return h.colorMultiplier(s, w, pos, tint); } catch (Throwable t) { return null; }
    }

    private static boolean colorEvents;

    private static void blockTints() {
        POSITIONAL_TINT.clear();
        if (!colorEvents) {
            // Forge's ColorHandlerEvent, once, where Forge's client fires it (BlockColors.init / ItemColors.init, after
            // the mods' pre-initialisation): the mods register their colour handlers here
            colorEvents = true;
            net.minecraft.client.renderer.color.BlockColors bcs = Minecraft.getMinecraft().getBlockColors();
            post(new net.minecraftforge.client.event.ColorHandlerEvent.Block(bcs));
            post(new net.minecraftforge.client.event.ColorHandlerEvent.Item(Minecraft.getMinecraft().getItemColors(), bcs));
        }
        if (probeBiome == null) {
            try {
                probeBiome = new net.minecraft.world.biome.Biome(new net.minecraft.world.biome.Biome.BiomeProperties("sc_probe").setWaterColor(PROBE_WATER)) {
                    @Override public int getGrassColorAtPos(BlockPos pos) { return PROBE_GRASS; }
                    @Override public int getFoliageColorAtPos(BlockPos pos) { return PROBE_FOLIAGE; }
                };
            } catch (Throwable t) {
                Host.log(1, "forge: no probe biome for the colour handlers: " + t);
            }
        }
        net.minecraft.client.renderer.color.BlockColors bc = Minecraft.getMinecraft().getBlockColors();
        BlockPos p1 = new BlockPos(0, 64, 0), p2 = new BlockPos(37, 71, -93);
        for (Block b : ForgeRegistries.BLOCKS.getValuesCollection()) {
            net.minecraft.client.renderer.color.IBlockColor h = bc.sc_handler(b);
            boolean vanillaBlock = b.getRegistryName() != null && b.getRegistryName().getNamespace().equals("minecraft");
            if (vanillaBlock) TINT_ONLY.remove(b);
            // vanilla's own handler on its own block: the engine's (render_colors.c)
            if (h == null || bc.sc_vanilla(b)) continue;
            int id = Block.getIdFromBlock(b);
            // the mod's handler is the block's now - on one of vanilla's tinted blocks too, in place of vanilla's
            // (BlockColors' map: the last registration wins); its answers follow
            boolean positional = false;
            if (vanillaBlock && probeBiome != null) {
                // vanilla's block keeps the engine's model; a handler that answers by position is asked there for
                // tint index 0, the one vanilla's models (and its fluid renderer) use
                for (int meta = 0; meta < 16 && !positional; meta++) {
                    IBlockState s;
                    try { s = b.getStateFromMeta(meta); } catch (Throwable t) { continue; }
                    Integer a = ask(h, s, new ProbeWorld(s, p1), p1, 0), c = ask(h, s, new ProbeWorld(s, p2), p2, 0);
                    positional = a != null && c != null && !a.equals(c);
                }
                if (positional) TINT_ONLY.put(b, 1);
            }
            nColorHandler(0, id, positional);
            for (int meta = 0; meta < 16; meta++) {
                IBlockState s;
                try { s = b.getStateFromMeta(meta); } catch (Throwable t) { continue; }
                for (int tint = 0; tint < 4; tint++) {
                    Integer none = ask(h, s, null, null, tint);
                    Integer a = probeBiome == null ? null : ask(h, s, new ProbeWorld(s, p1), p1, tint);
                    Integer c = probeBiome == null ? null : ask(h, s, new ProbeWorld(s, p2), p2, tint);
                    int color;
                    if (a != null && a.equals(c)) {
                        int v = a & 0xFFFFFF;
                        if (a == -1) continue;
                        color = v == PROBE_GRASS ? TINT_BIOME | 1 : v == PROBE_FOLIAGE ? TINT_BIOME | 2 : v == PROBE_WATER ? TINT_BIOME | 3 : v;
                    } else if (a != null && c != null) {
                        POSITIONAL_TINT.add(b);
                        if (none == null || none == -1) continue;
                        color = none & 0xFFFFFF;
                    } else {
                        if (none == null || none == -1) continue;
                        color = none & 0xFFFFFF;
                    }
                    if (TRACE) Host.log(0, "models: tint " + b.getRegistryName() + "@" + meta + "/" + tint + " -> " + Integer.toHexString(color)
                                           + (POSITIONAL_TINT.contains(b) ? " (per position)" : ""));
                    nBlockTint(id, meta, tint, color);
                }
            }
        }
    }

    /** the mods' item colour handlers, asked for every item subtype */
    private static void tints() {
        net.minecraft.client.renderer.color.ItemColors ic = Minecraft.getMinecraft().getItemColors();
        for (Item it : ForgeRegistries.ITEMS.getValuesCollection()) {
            net.minecraft.client.renderer.color.IItemColor h = ic.sc_handler(it);
            if (h == null || ic.sc_vanilla(it)) continue;   // vanilla's own handler: the engine colours the item itself
            int id = Registrar.engineItemId(it);
            if (id <= 0) continue;
            nColorHandler(1, id, false);   // the item's handler now, vanilla's own replaced (ItemColors' map)
            NonNullList<ItemStack> sub = NonNullList.create();
            try { it.getSubItems(CreativeTabs.SEARCH, sub); } catch (Throwable t) { /* none */ }
            if (sub.isEmpty()) sub.add(new ItemStack(it));
            for (ItemStack st : sub) {
                for (int tint = 0; tint < 4; tint++) {
                    try {
                        int c = h.colorMultiplier(st, tint);
                        if (c != -1) nItemTint(id, st.getMetadata(), tint, c & 0xFFFFFF);
                    } catch (Throwable t) { /* untinted */ }
                }
            }
        }
    }

    /* ------------------------------------------------------------------ the mods' blockstate and model JSON */

    /** the loader of the mods' JSON between the stitch (its textures) and the bake */
    private static ModelLoader jsonLoader;
    /** the item locations the engine's own item model already covers (models/item/<name>.json of the item's name) */
    private static final java.util.Set<ModelResourceLocation> ENGINE_ITEMS = new java.util.HashSet<>();
    /** the locations a ModelBakeEvent handler put a model of its own at */
    private static final java.util.Set<ModelResourceLocation> MOD_BAKED = new java.util.HashSet<>();

    /** Forge's ModelLoader, for the mods' blocks and items: every state's location (through the block's state mapper)
     *  and every item's (mesh definition, custom locations, the default), loaded as Forge loads them - a blockstate
     *  in Forge's format included, which the engine does not read - and their textures registered for the stitch */
    private static void loadJson(TextureMap map, ModelLoader loader) {
        long t0 = System.nanoTime();
        int blocks = 0, items = 0;
        long t1 = System.nanoTime();
        ENGINE_ITEMS.clear();
        // ModelLoader.loadBlocks and loadItemModels' bars on the loading screen, a step per block and item, as
        // Forge's: thousands of them in a large pack, and seconds with nothing else moving
        List<Block> modBlocks = new ArrayList<>();
        for (Block b : ForgeRegistries.BLOCKS.getValuesCollection())
            if (b.getRegistryName() != null && !b.getRegistryName().getNamespace().equals("minecraft") && !Registrar.isEngineThing(b)) modBlocks.add(b);   // a Lua block: the engine models it
        List<Item> modItems = new ArrayList<>();
        for (Item it : ForgeRegistries.ITEMS.getValuesCollection())
            if (it.getRegistryName() != null && !it.getRegistryName().getNamespace().equals("minecraft") && !Registrar.isEngineThing(it)) modItems.add(it);
        ProgressManager.ProgressBar blockBar = ProgressManager.push("ModelLoader: blocks", modBlocks.size());
        for (Block b : modBlocks) {
            blockBar.step(b.getRegistryName().toString());
            try {
                long tb = System.nanoTime();
                LOCATIONS.remove(b);
                Map<IBlockState, ModelResourceLocation> locs = locations(b);
                long tm = System.nanoTime();
                loader.sc_loadBlock(b, locs);
                blocks++;
                if (TRACE && System.nanoTime() - tb > 30000000L) Host.log(0, "models: " + b.getRegistryName() + " mapper " + (tm - tb) / 1000000 + " ms, load " + (System.nanoTime() - tm) / 1000000 + " ms");
            } catch (Throwable t) {
                Host.log(1, "forge: the blockstate of " + b.getRegistryName() + ": " + t);
            }
        }
        ProgressManager.pop(blockBar);
        long t2 = System.nanoTime();
        ProgressManager.ProgressBar itemBar = ProgressManager.push("ModelLoader: items", modItems.size());
        for (Item it : modItems) {
            itemBar.step(it.getRegistryName().toString());
            java.util.Set<ModelResourceLocation> locs = new java.util.LinkedHashSet<>(itemLocations(it).values());
            // and every name the mod registered for it (ModelBakery.registerItemVariants: a mesh definition's choices)
            for (String v : ModelLoader.sc_variantNames(it)) {
                try { locs.add(ModelLoader.getInventoryVariant(v)); } catch (RuntimeException e) { /* not a name */ }
            }
            for (ModelResourceLocation mrl : locs) {
                if (mrl == null) continue;
                // an item whose model is models/item/<its name>.json is the engine's own (it extrudes a flat item's
                // edges, as vanilla does); the rest - a blockstate's inventory variant, another name, a model per
                // metadata - are the mods'. Both are loaded and baked into the registry, where a ModelBakeEvent
                // handler looks for them to wrap (Botania's mana blaster); the engine's stays what the engine draws
                // unless a handler put a model of its own in its place
                if (engineCovers(it, mrl)) ENGINE_ITEMS.add(mrl);
                try { loader.sc_loadItem(mrl); items++; }
                catch (Throwable t) { Host.log(1, "forge: the item model " + mrl + ": " + t); }
            }
        }
        ProgressManager.pop(itemBar);
        long t3 = System.nanoTime();
        int n = 0;
        for (ResourceLocation tex : loader.sc_textures()) {
            try { map.registerSprite(tex); n++; } catch (Throwable ignored) { /* not a name */ }
        }
        jsonLoader = loader;
        long t4 = System.nanoTime();
        Host.log(0, String.format("forge: the mods' blockstate and model JSON: %d block(s), %d item location(s), %d texture(s) (%d ms)",
                                  blocks, items, n, (t4 - t0) / 1000000));
        if (TRACE) Host.log(0, String.format("models: loader %d ms, blocks %d ms, items %d ms, textures %d ms", (t1 - t0) / 1000000,
                                             (t2 - t1) / 1000000, (t3 - t2) / 1000000, (t4 - t3) / 1000000));
    }

    /** the models baked into the registry (before ModelBakeEvent, whose handlers may wrap them) */
    private static void bakeJson(ModelLoader loader) {
        Map<ModelResourceLocation, IBakedModel> m;
        try {
            m = loader.sc_bake(l -> textureMap().getAtlasSprite(l.toString()));
        } catch (Throwable t) {
            Host.log(1, "forge: baking the mods' model JSON: " + t);
            Host.logThrowable(t);
            return;
        }
        for (Map.Entry<ModelResourceLocation, IBakedModel> e : m.entrySet()) registry.putObject(e.getKey(), e.getValue());
        jsonBaked = m.size();
    }

    private static int jsonBaked;

    /** after ModelBakeEvent: the locations neither the JSON nor a mod's own baking gave a model (a mod that bakes all
     *  of its models in code - IndustrialCraft - has no JSON to load, and nothing is missing) */
    private static void reportJson(ModelLoader loader) {
        int missing = 0, shown = 0;
        for (Map.Entry<ResourceLocation, Exception> e : loader.sc_exceptions().entrySet()) {
            // a location the JSON had nothing for has the missing model (Forge's), unless a mod baked its own there
            if (!(e.getKey() instanceof ModelResourceLocation)) {
                // a file a mod's own model loader failed on (CodeChicken Lib keeps its blockstate files' here)
                if (TRACE) Host.log(0, "models: " + e.getKey() + ": " + chain(e.getValue()));
                continue;
            }
            if (MOD_BAKED.contains(e.getKey())) continue;
            if (registry.getObject((ModelResourceLocation) e.getKey()) != null && !loader.sc_missing((ModelResourceLocation) e.getKey())) continue;
            missing++;
            if (shown++ >= (TRACE ? 1000 : 12)) continue;
            Throwable c = e.getValue();
            while (c.getCause() != null && c.getCause() != c) c = c.getCause();
            Host.log(1, "forge: no model for " + e.getKey() + ": " + (c == e.getValue() ? c.toString() : e.getValue().getMessage() + " <- " + c));
        }
        Host.log(0, "forge: baked " + jsonBaked + " model location(s) of the mods' JSON" + (missing == 0 ? "" : "; " + missing + " location(s) have no model"));
    }

    /** an exception and its causes on one line, for the model trace */
    private static String chain(Throwable t) {
        StringBuilder b = new StringBuilder();
        for (int i = 0; t != null && i < 8; t = t.getCause() == t ? null : t.getCause(), i++) b.append(i == 0 ? "" : " <- ").append(t);
        return b.toString();
    }

    private static final java.util.Map<String, Boolean> ITEM_JSON = new HashMap<>();

    private static boolean engineCovers(Item it, ModelResourceLocation mrl) {
        if (it instanceof ItemBlock) return false;
        if (!"inventory".equals(mrl.getVariant()) || !mrl.getNamespace().equals(it.getRegistryName().getNamespace())
            || !mrl.getPath().equals(it.getRegistryName().getPath())) return false;
        String key = mrl.getNamespace() + ":" + mrl.getPath();
        Boolean has = ITEM_JSON.get(key);
        if (has == null) {
            has = slopcraft.forge.NativeBridge.assetRead(mrl.getNamespace(), "models/item/" + mrl.getPath() + ".json") != null;
            ITEM_JSON.put(key, has);
        }
        return has;
    }

    /** an item's model location for each of its subtypes' metadata, as ItemModelMesher finds it */
    private static Map<Integer, ModelResourceLocation> itemLocations(Item it) {
        Map<Integer, ModelResourceLocation> out = new java.util.LinkedHashMap<>();
        NonNullList<ItemStack> sub = NonNullList.create();
        try { it.getSubItems(CreativeTabs.SEARCH, sub); } catch (Throwable t) { /* an item that needs the game running */ }
        if (sub.isEmpty()) sub.add(new ItemStack(it));
        Map<Integer, ModelResourceLocation> custom = ModelLoader.sc_itemModels(it);
        ItemMeshDefinition mesh = ModelLoader.sc_meshDefinition(it);
        for (ItemStack st : sub) {
            int meta = st.getMetadata();
            if (out.containsKey(meta)) continue;
            ModelResourceLocation mrl = null;
            try { if (mesh != null) mrl = mesh.getModelLocation(st); } catch (Throwable t) { /* a mesh that needs the game running */ }
            if (mrl == null && custom != null) mrl = custom.get(meta);
            if (mrl == null) mrl = new ModelResourceLocation(it.getRegistryName(), "inventory");
            out.put(meta, mrl);
        }
        if (custom != null) for (Map.Entry<Integer, ModelResourceLocation> e : custom.entrySet()) out.putIfAbsent(e.getKey(), e.getValue());
        return out;
    }

    /* ------------------------------------------------------------------ blocks */

    private static final Map<Block, Map<IBlockState, ModelResourceLocation>> LOCATIONS = new HashMap<>();
    private static final Map<Block, List<IBlockState>> VALID = new HashMap<>();
    private static final java.util.Set<Block> traced = new java.util.HashSet<>();

    private static Map<IBlockState, ModelResourceLocation> locations(Block b) {
        return LOCATIONS.computeIfAbsent(b, k -> {
            IStateMapper m = ModelLoader.sc_stateMapper(k);
            if (m == null) m = new DefaultStateMapper();
            return m.putStateModelLocations(k);
        });
    }

    /** BlockRendererDispatcher.getModelForState: the mod's baked model of the state, or the missing model */
    public static IBakedModel modelForState(IBlockState s) {
        if (s == null) return missingModel();
        try {
            IBakedModel m = modelOf(s.getBlock(), s);
            return m != null ? m : missingModel();
        } catch (Throwable t) {
            return missingModel();
        }
    }

    private static IBakedModel modelOf(Block b, IBlockState s) {
        ModelResourceLocation mrl = locations(b).get(s);
        return mrl == null ? null : registry.getObject(mrl);
    }

    /* the game runs under SRG names, so a vanilla method is looked for by its SRG name (getActualState is
     * func_176221_a); Forge's own getExtendedState keeps its name */
    private static Class<?> declarer(Block b, String... names) {
        for (String n : names) {
            try { return b.getClass().getMethod(n, IBlockState.class, net.minecraft.world.IBlockAccess.class, BlockPos.class).getDeclaringClass(); }
            catch (NoSuchMethodException ignored) { /* the other name */ }
        }
        return Block.class;
    }

    private static boolean dynamicModel(Block b) {
        return declarer(b, "func_176221_a", "getActualState") != Block.class || declarer(b, "getExtendedState") != Block.class;
    }

    private static boolean dynamic(Block b) {
        return dynamicModel(b) || POSITIONAL_TINT.contains(b);
    }

    /* A block that is dynamic only for its colour handler (Twilight Forest's leaves: a 3x3 average of the biomes
     * around, and the rainbow oak's colour by position) has the same model wherever it stands: its actual and
     * extended states are the state itself, and if no state's model depends on the position's random either, what
     * resolve would hand the engine at any position is the state's own model, already baked. Such a block is
     * resolved for its colours alone (resolveMany): the tint indices its quads use (and 0, which the digging
     * particles ask for), answered by its handler at the position, as vanilla's BlockModelRenderer asks per quad.
     * The value is that mask of tint indices, by block. */
    private static final Map<Block, Integer> TINT_ONLY = new HashMap<>();

    /** the same quads at a few positions' randoms as at the bake's (MathHelper.getPositionRandom, as resolve uses) */
    private static boolean positionFree(IBakedModel m, IBlockState s, Quads q0) {
        if (m instanceof net.minecraft.client.renderer.block.model.WeightedBakedModel) return false;
        BlockPos[] probe = {new BlockPos(1, 64, 0), new BlockPos(0, 70, 1), new BlockPos(-37, 12, 91), new BlockPos(1234, 200, -567),
                            new BlockPos(-8, 33, -8), new BlockPos(29999, 1, 77)};
        for (BlockPos p : probe) {
            Quads q = quads(m, s, MathHelper.getPositionRandom(p));
            if (q.count != q0.count || !java.util.Arrays.equals(q.data, q0.data)) return false;
        }
        return true;
    }

    private static boolean bakeBlock(Block b) {
        List<IBlockState> valid = b.getBlockState().getValidStates();
        VALID.put(b, valid);
        LOCATIONS.remove(b);
        int id = Block.getIdFromBlock(b);
        boolean any = false;
        Throwable first = null;
        IBlockState firstState = null;
        java.util.Set<Integer> failed = new java.util.HashSet<>();
        TINT_ONLY.remove(b);
        boolean tintOnly = POSITIONAL_TINT.contains(b) && !dynamicModel(b);
        int tintMask = 1;
        for (int i = 0; i < valid.size(); i++) {
            IBlockState s = valid.get(i);
            IBakedModel m;
            Quads q;
            // one state whose model throws costs that state, not the block
            try {
                m = modelOf(b, s);
                if (m == null) continue;
                q = quads(m, s, 0L);
            } catch (Throwable t) {
                // a model a mod builds from the world (IndustrialCraft's generator, from its tile entity) has nothing
                // to build from here: that state is resolved per position instead, where a failure is reported
                failed.add(i);
                if (first == null) { first = t; firstState = s; }
                if (TRACE) { Host.log(1, "forge: the model of " + s + " failed here: " + t); Host.logThrowable(t); }
                continue;
            }
            if (TRACE && !traced.contains(b) && q.count > 0) {
                traced.add(b);
                BakedQuad bq = null;
                for (EnumFacing f : EnumFacing.values()) { List<BakedQuad> l = m.getQuads(s, f, 0L); if (!l.isEmpty()) { bq = l.get(0); break; } }
                TextureAtlasSprite sp = bq == null ? null : bq.getSprite();
                Host.log(0, "models: " + b.getRegistryName() + " state 0: " + q.count + " quads; quad 0 uv " + q.data[12] + "," + q.data[13] + " .. " + q.data[16] + "," + q.data[17]
                            + " sprite " + (sp == null ? "?" : sp.getIconName() + " [" + sp.getMinU() + "," + sp.getMinV() + " - " + sp.getMaxU() + "," + sp.getMaxV() + "] engine " + (int) q.data[24])
                            + " pos " + q.data[0] + "," + q.data[1] + "," + q.data[2]);
            }
            nBlockState(id, i, q.data, q.count, m.isAmbientOcclusion(), sprite(m.getParticleTexture()));
            any = true;
            if (tintOnly) {
                try { tintOnly = positionFree(m, s, q); } catch (Throwable t) { tintOnly = false; }
                for (int k = 0; k < q.count; k++) {
                    int tint = (int) q.data[k * 25 + 21];
                    if (tint >= 0 && tint < 4) tintMask |= 1 << tint;
                }
            }
        }
        if (!any) {
            if (first != null) Host.log(1, "forge: the model of " + firstState + " failed: " + first);
            return false;
        }
        boolean dyn = dynamic(b);
        // a state whose model failed here is resolved per position, model and all
        if (tintOnly && failed.isEmpty()) TINT_ONLY.put(b, tintMask);
        if (TRACE && TINT_ONLY.containsKey(b)) Host.log(0, "models: " + b.getRegistryName() + " is resolved for its tints only, mask " + tintMask);
        for (int meta = 0; meta < 16; meta++) {
            IBlockState s;
            try { s = b.getStateFromMeta(meta); } catch (Throwable t) { continue; }
            int idx = valid.indexOf(s);
            nBlockMeta(id, meta, idx, dyn || failed.contains(idx));
        }
        return true;
    }

    /** the engine asks for a dynamic block's model at a position of the client's world (game thread) */
    static void resolve(int dim, int x, int y, int z) {
        World w = Peers.world(dim, true);
        BlockPos pos = new BlockPos(x, y, z);
        resolve(w, pos, w.getBlockState(pos), x, y, z);
    }

    /** resolve for every position of xyz (x, y, z each): the positions of a chunk that arrived, or around a block that
     *  changed (mods_models.c), in one call; those of a block whose colours alone follow the position go back to the
     *  engine together at the end */
    static void resolveMany(int dim, int[] xyz) {
        World w = Peers.world(dim, true);
        int n = xyz.length / 3, tn = 0;
        int[] tp = null, tv = null;
        net.minecraft.client.renderer.color.BlockColors bc = Minecraft.getMinecraft().getBlockColors();
        for (int i = 0; i < n; i++) {
            int x = xyz[i * 3], y = xyz[i * 3 + 1], z = xyz[i * 3 + 2];
            BlockPos pos = new BlockPos(x, y, z);
            IBlockState s = w.getBlockState(pos);
            Block b = s.getBlock();
            Integer mask = TINT_ONLY.get(b);
            net.minecraft.client.renderer.color.IBlockColor h = mask == null ? null : bc.sc_handler(b);
            if (h == null) {
                // a block whose model the engine draws (vanilla's, a Lua mod's) is another front end's to resolve
                if (b.getRegistryName() == null || b.getRegistryName().getNamespace().equals("minecraft") || Registrar.isEngineThing(b)) continue;
                resolve(w, pos, s, x, y, z);
                continue;
            }
            if (tp == null) { tp = new int[n * 3]; tv = new int[n * 4]; }
            tp[tn * 3] = x; tp[tn * 3 + 1] = y; tp[tn * 3 + 2] = z;
            for (int t = 0; t < 4; t++) {
                int c = -1;
                if ((mask >> t & 1) != 0) {
                    try { c = h.colorMultiplier(s, w, pos, t); c = c == -1 ? -1 : c & 0xFFFFFF; }
                    catch (Throwable e) { c = -1; }
                }
                tv[tn * 4 + t] = c;
            }
            tn++;
        }
        if (tn > 0) nPositionTintsOnly(tp, tv, tn);
    }

    private static void resolve(World w, BlockPos pos, IBlockState s, int x, int y, int z) {
        Block b = s.getBlock();
        try {
            IBlockState actual = b.getActualState(s, w, pos);
            IBlockState ext = b.getExtendedState(actual, w, pos);
            IBakedModel m = modelOf(b, actual);
            if (m == null) m = modelOf(b, s);
            if (m == null) return;
            Quads q = quads(m, ext, MathHelper.getPositionRandom(pos));
            if (TRACE) Host.log(0, "models: resolve " + b.getRegistryName() + " at " + pos + " actual " + actual + " -> " + q.count + " quads"
                                   + (q.count > 0 ? "; uv " + q.data[12] + "," + q.data[13] + " .. " + q.data[16] + "," + q.data[17] : ""));
            nPosition(x, y, z, q.data, q.count, m.isAmbientOcclusion(), sprite(m.getParticleTexture()));
            positionTints(w, pos, actual, x, y, z);
        } catch (Throwable t) {
            Host.log(1, "forge: the model of " + b.getRegistryName() + " at " + pos + ": " + t);
        }
    }

    /** the block's colour handler asked with the world and the position (a cable's paint is in its tile entity) */
    private static void positionTints(World w, BlockPos pos, IBlockState s, int x, int y, int z) {
        net.minecraft.client.renderer.color.IBlockColor h = Minecraft.getMinecraft().getBlockColors().sc_handler(s.getBlock());
        if (h == null) return;
        int[] t = {-1, -1, -1, -1};
        for (int i = 0; i < 4; i++) {
            try { int c = h.colorMultiplier(s, w, pos, i); t[i] = c == -1 ? -1 : c & 0xFFFFFF; }
            catch (Throwable e) { t[i] = -1; }
        }
        nPositionTints(x, y, z, t);
    }

    /* ------------------------------------------------------------------ items */

    private static int bakeItem(Item it) {
        int n = 0;
        int id = Registrar.engineItemId(it);
        if (id <= 0) return 0;
        List<ItemStack> stacks = new ArrayList<>();
        NonNullList<ItemStack> sub = NonNullList.create();
        try { it.getSubItems(CreativeTabs.SEARCH, sub); } catch (Throwable t) { /* an item that needs the game running */ }
        if (sub.isEmpty()) sub.add(new ItemStack(it));
        stacks.addAll(sub);
        Map<Integer, ModelResourceLocation> custom = ModelLoader.sc_itemModels(it);
        // ModelLoader.onRegisterItems: every metadata a custom location was set for has its model, a subtype or not
        // (Twilight Forest's experiment_115 at 3 is the lich's shield, which its LayerShields draws)
        if (custom != null) for (Integer meta : custom.keySet()) if (meta != null && meta >= 0) stacks.add(new ItemStack(it, 1, meta));
        ItemMeshDefinition mesh = ModelLoader.sc_meshDefinition(it);
        Map<Integer, Boolean> done = new HashMap<>();
        for (ItemStack st : stacks) {
            int meta = st.getMetadata();
            if (done.containsKey(meta)) continue;
            done.put(meta, true);
            ModelResourceLocation mrl = null;
            if (mesh != null) mrl = mesh.getModelLocation(st);
            if (mrl == null && custom != null) mrl = custom.get(meta);
            if (mrl == null) mrl = new ModelResourceLocation(it.getRegistryName(), "inventory");
            // the engine's own model of the item's name stays unless a mod put a baked model of its own there
            IBakedModel m = ENGINE_ITEMS.contains(mrl) && !MOD_BAKED.contains(mrl) ? null : registry.getObject(mrl);
            if (TRACE && m == null) Host.log(0, "models: item " + it.getRegistryName() + "@" + meta + " " + mrl + " -> no model");
            if (m == null) continue;
            if (m.isBuiltInRenderer()) BUILTIN.put(it.getRegistryName() + "@" + meta, m);
            m = m.getOverrides().handleItemState(m, st, null, null);
            if (TRACE) {
                Quads tq = quads(m, null, 0L);
                TextureAtlasSprite ps = m.getParticleTexture();
                Host.log(0, "models: item " + it.getRegistryName() + "@" + meta + " " + mrl + " -> " + m.getClass().getSimpleName() + " " + tq.count
                            + " quads gui3d=" + m.isGui3d() + " builtin=" + m.isBuiltInRenderer() + " particle=" + (ps == null ? "null" : ps.getIconName()));
            }
            if (pushItem(id, meta, m)) n++;
        }
        return n;
    }

    /** the models of the items whose model is builtin/entity, as baked (before a stack's overrides), by item@meta */
    private static final Map<String, IBakedModel> BUILTIN = new java.util.concurrent.ConcurrentHashMap<>();

    /** ItemModelMesher.getItemModel for an item the engine hands to its TileEntityItemStackRenderer */
    public static IBakedModel builtinModel(ItemStack st) {
        if (st == null || st.isEmpty() || st.getItem().getRegistryName() == null) return null;
        IBakedModel m = BUILTIN.get(st.getItem().getRegistryName() + "@" + st.getMetadata());
        return m != null ? m : BUILTIN.get(st.getItem().getRegistryName() + "@0");
    }

    /** ItemModelMesher.register after the bake: the item's model now */
    public static void itemRegistered(Item it) {
        if (!wired) return;
        try { bakeItem(it); } catch (Throwable t) { Host.log(1, "forge: models of " + it.getRegistryName() + ": " + t); }
    }

    private static boolean pushItem(int id, int meta, IBakedModel m) {
        Quads q = quads(m, null, 0L);
        float[] display = new float[8 * 9];
        boolean[] has = new boolean[8];
        ItemCameraTransforms t = m.getItemCameraTransforms();
        ItemCameraTransforms.TransformType[] order = {ItemCameraTransforms.TransformType.GUI, ItemCameraTransforms.TransformType.GROUND,
            ItemCameraTransforms.TransformType.FIXED, ItemCameraTransforms.TransformType.THIRD_PERSON_RIGHT_HAND,
            ItemCameraTransforms.TransformType.FIRST_PERSON_RIGHT_HAND, ItemCameraTransforms.TransformType.HEAD,
            ItemCameraTransforms.TransformType.THIRD_PERSON_LEFT_HAND, ItemCameraTransforms.TransformType.FIRST_PERSON_LEFT_HAND};
        for (int i = 0; i < 8; i++) {
            ItemTransformVec3f v = t == null ? ItemTransformVec3f.DEFAULT : t.getTransform(order[i]);
            if (v == ItemTransformVec3f.DEFAULT || v == null) v = perspective(m, order[i]);
            if (v == ItemTransformVec3f.DEFAULT || v == null) continue;
            has[i] = true;
            display[i * 9] = v.rotation.x; display[i * 9 + 1] = v.rotation.y; display[i * 9 + 2] = v.rotation.z;
            display[i * 9 + 3] = v.translation.x; display[i * 9 + 4] = v.translation.y; display[i * 9 + 5] = v.translation.z;
            display[i * 9 + 6] = v.scale.x; display[i * 9 + 7] = v.scale.y; display[i * 9 + 8] = v.scale.z;
        }
        if (TRACE) {
            StringBuilder sb = new StringBuilder("models: display of item " + id + "@" + meta + " (" + m.getClass().getSimpleName() + "):");
            for (int i = 0; i < 8; i++) if (has[i]) sb.append(" ").append(order[i]).append("=").append(java.util.Arrays.toString(java.util.Arrays.copyOfRange(display, i * 9, i * 9 + 9)));
            Host.log(0, sb.toString());
        }
        nItem(id, meta, q.data, q.count, m.isGui3d(), sprite(m.getParticleTexture()), display, has);
        if (m.isBuiltInRenderer()) nItemBuiltin(id, meta);
        return true;
    }

    /** a model that places itself (IBakedModel.handlePerspective - IndustrialCraft's items keep no
     *  ItemCameraTransforms, they answer with a matrix per perspective): that matrix as the transform the engine
     *  applies (translate, rotate about x then y then z, scale - ItemTransformVec3f.apply): the matrix is that
     *  transform's own TRSR, so it is taken apart into it. */
    private static ItemTransformVec3f perspective(IBakedModel m, ItemCameraTransforms.TransformType type) {
        try {
            org.apache.commons.lang3.tuple.Pair<? extends IBakedModel, javax.vecmath.Matrix4f> p = m.handlePerspective(type);
            if (p == null || p.getRight() == null) return null;
            javax.vecmath.Matrix4f x = p.getRight();
            if (new net.minecraftforge.common.model.TRSRTransformation(x).isIdentity()) return null;
            float sx = (float) Math.sqrt(x.m00 * x.m00 + x.m10 * x.m10 + x.m20 * x.m20);
            float sy = (float) Math.sqrt(x.m01 * x.m01 + x.m11 * x.m11 + x.m21 * x.m21);
            float sz = (float) Math.sqrt(x.m02 * x.m02 + x.m12 * x.m12 + x.m22 * x.m22);
            if (sx == 0 || sy == 0 || sz == 0) return null;
            double r00 = x.m00 / sx, r01 = x.m01 / sy, r02 = x.m02 / sz;
            double r10 = x.m10 / sx, r11 = x.m11 / sy, r12 = x.m12 / sz;
            double r20 = x.m20 / sx, r21 = x.m21 / sy, r22 = x.m22 / sz;
            // R = Rx(a) Ry(b) Rz(c)
            double b = Math.asin(Math.max(-1.0, Math.min(1.0, r02))), a, c;
            if (Math.abs(Math.cos(b)) > 1.0E-6) { a = Math.atan2(-r12, r22); c = Math.atan2(-r01, r00); }
            else { a = Math.atan2(r21, r11); c = 0.0; }
            return new ItemTransformVec3f(new org.lwjgl.util.vector.Vector3f((float) Math.toDegrees(a), (float) Math.toDegrees(b), (float) Math.toDegrees(c)),
                                          new org.lwjgl.util.vector.Vector3f(x.m03, x.m13, x.m23),
                                          new org.lwjgl.util.vector.Vector3f(sx, sy, sz));
        } catch (Throwable e) {
            return null;
        }
    }

    /* ------------------------------------------------------------------ quads */

    static final class Quads { float[] data; int count; }

    private static final Map<String, Integer> SPRITES = new HashMap<>();

    private static int sprite(TextureAtlasSprite s) {
        if (s == null) return 0;
        String name = s.getIconName().equals("missingno") ? "missingno" : engineName(s.getIconName());
        Integer i = SPRITES.get(name);
        if (i == null) {
            i = Math.max(0, nFindSprite(name));
            SPRITES.put(name, i);
        }
        return i;
    }

    /** every quad of a model for a state (every side, then the general ones) in the engine's layout */
    private static Quads quads(IBakedModel m, IBlockState state, long rand) {
        List<float[]> out = new ArrayList<>();
        // a block's model is asked once for each layer the block is drawn in, as Forge's chunk builder does (a model
        // may give a layer's quads only); a quad two layers both give is taken once
        List<net.minecraft.util.BlockRenderLayer> layers = new ArrayList<>();
        if (state != null) {
            try {
                for (net.minecraft.util.BlockRenderLayer l : net.minecraft.util.BlockRenderLayer.values())
                    if (state.getBlock().canRenderInLayer(state, l)) layers.add(l);
            } catch (Throwable t) { layers.clear(); }
        }
        if (layers.isEmpty()) layers.add(null);
        java.util.Set<BakedQuad> seen = java.util.Collections.newSetFromMap(new java.util.IdentityHashMap<>());
        try {
            for (net.minecraft.util.BlockRenderLayer l : layers) {
                net.minecraftforge.client.ForgeHooksClient.setRenderLayer(l);
                for (EnumFacing side : EnumFacing.values())
                    for (BakedQuad q : m.getQuads(state, side, rand)) if (seen.add(q)) out.add(quad(q, side.getIndex()));
                for (BakedQuad q : m.getQuads(state, null, rand)) if (seen.add(q)) out.add(quad(q, -1));
            }
        } finally {
            net.minecraftforge.client.ForgeHooksClient.setRenderLayer(null);
        }
        Quads r = new Quads();
        r.count = out.size();
        r.data = new float[r.count * 25];
        for (int i = 0; i < r.count; i++) System.arraycopy(out.get(i), 0, r.data, i * 25, 25);
        return r;
    }

    private static float[] quad(BakedQuad q, int cull) {
        float[] f = new float[25];
        int[] v = q.getVertexData();
        VertexFormat fmt = q.getFormat();
        int stride = fmt.getIntegerSize();
        int uv = fmt.getUvOffsetById(0) / 4;
        for (int i = 0; i < 4; i++) {
            int o = i * stride;
            f[i * 3] = Float.intBitsToFloat(v[o]);
            f[i * 3 + 1] = Float.intBitsToFloat(v[o + 1]);
            f[i * 3 + 2] = Float.intBitsToFloat(v[o + 2]);
            f[12 + i * 2] = Float.intBitsToFloat(v[o + uv]);
            f[12 + i * 2 + 1] = Float.intBitsToFloat(v[o + uv + 1]);
        }
        f[20] = q.getFace() == null ? 1 : q.getFace().getIndex();
        f[21] = q.hasTintIndex() ? q.getTintIndex() : -1;
        f[22] = q.shouldApplyDiffuseLighting() ? 1 : 0;
        f[23] = cull;
        f[24] = sprite(q.getSprite());
        return f;
    }

    private static void post(net.minecraftforge.fml.common.eventhandler.Event e) {
        try { MinecraftForge.EVENT_BUS.post(e); }
        catch (Throwable t) { Host.log(1, "forge: a handler of " + e.getClass().getSimpleName() + " failed: " + t); Host.logThrowable(t); }
    }
}

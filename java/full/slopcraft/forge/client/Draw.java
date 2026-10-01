/* Draw - what a Forge mod draws in the world, recorded for the engine to replay (src/mods_draw.c).
 *
 * While the engine runs one of its drawing passes (pass(): the tile entity renderers, the world-last pass that
 * posts RenderWorldLastEvent, the HUD), vanilla's drawing calls a mod makes - GlStateManager, TextureManager.bindTexture,
 * Tessellator / BufferBuilder, FontRenderer - are recorded here in the engine's op layout (mods.h, MOD_OP_*), and the
 * list goes back to C in one piece. Outside a pass the same calls record nothing. The HUD pass records through
 * slopcraft.forge.GuiOps instead, since what a mod draws over the HUD is GUI drawing, and the engine replays that
 * with its GUI code. */
package slopcraft.forge.client;

import java.util.ArrayList;
import java.util.List;

import net.minecraft.client.Minecraft;
import net.minecraft.entity.Entity;
import net.minecraft.tileentity.TileEntity;
import net.minecraft.client.renderer.tileentity.TileEntitySpecialRenderer;
import net.minecraft.world.World;
import net.minecraftforge.common.MinecraftForge;
import slopcraft.forge.GuiOps;
import slopcraft.forge.Host;
import slopcraft.forge.Tiles;

public final class Draw {
    private Draw() {}

    /* mods.h */
    public static final int PUSH = 1, POP = 2, TRANSLATE = 3, ROTATE = 4, SCALE = 5, MULT_MATRIX = 6, COLOR = 7, BIND = 8,
        ENABLE = 9, DISABLE = 10, DEPTH_MASK = 11, BLEND_FUNC = 12, LINE_WIDTH = 13, ALPHA_FUNC = 14, SHADE = 15,
        DEPTH_FUNC = 16, POLYGON_OFFSET = 17, DRAW = 18, TEXT = 19, ITEM = 20, BLOCK = 21, MATRIX_MODE = 22,
        LOAD_IDENTITY = 23, SKULL = 24, FOG = 25, CULL_FACE = 26;
    public static final int CAP_BLEND = 1, CAP_TEXTURE = 2, CAP_DEPTH = 3, CAP_CULL = 4, CAP_LIGHTING = 5, CAP_ALPHA = 6,
        CAP_FOG = 7, CAP_RESCALE_NORMAL = 8, CAP_POLYGON_OFFSET = 9, CAP_COLOR_MATERIAL = 10;
    public static final int VF_TEX = 1, VF_COLOR = 2, VF_LIGHT = 4, VF_NORMAL = 8;
    static final int PASS_TILES = 0, PASS_WORLD = 1, PASS_HUD = 2;

    static volatile boolean wired;
    static native double[] nViewPos(float partial);

    private static boolean on;
    private static int[] ops = new int[1024];
    private static int nops;
    private static float[] f = new float[4096];
    private static int nf;
    private static final List<String> strings = new ArrayList<>();

    public static boolean recording() { return on; }

    private static void op(int... v) {
        if (nops + v.length > ops.length) ops = java.util.Arrays.copyOf(ops, Math.max(ops.length * 2, nops + v.length));
        System.arraycopy(v, 0, ops, nops, v.length);
        nops += v.length;
    }

    private static void fl(float... v) {
        if (nf + v.length > f.length) f = java.util.Arrays.copyOf(f, Math.max(f.length * 2, nf + v.length));
        System.arraycopy(v, 0, f, nf, v.length);
        nf += v.length;
    }

    private static int str(String s) {
        strings.add(s == null ? "" : s);
        return strings.size() - 1;
    }

    /* ---- the recording calls (GlStateManager, BufferBuilder, TextureManager, FontRenderer route here) */
    public static void push() { if (on) op(PUSH); }
    public static void pop() { if (on) op(POP); }
    public static void translate(float x, float y, float z) { if (on) { op(TRANSLATE); fl(x, y, z); } }
    public static void rotate(float a, float x, float y, float z) { if (on) { op(ROTATE); fl(a, x, y, z); } }
    public static void scale(float x, float y, float z) { if (on) { op(SCALE); fl(x, y, z); } }
    public static void multMatrix(float[] m16) { if (on && m16 != null && m16.length >= 16) { op(MULT_MATRIX); fl(java.util.Arrays.copyOf(m16, 16)); } }
    public static void color(float r, float g, float b, float a) { if (on) { op(COLOR); fl(r, g, b, a); } }
    public static void bind(String location) { if (on) op(BIND, str(location)); }
    public static void enable(int cap) { if (on) op(ENABLE, cap); }
    public static void disable(int cap) { if (on) op(DISABLE, cap); }
    public static void depthMask(boolean b) { if (on) op(DEPTH_MASK, b ? 1 : 0); }
    public static void blendFunc(int src, int dst) { if (on) op(BLEND_FUNC, src, dst); }
    public static void lineWidth(float w) { if (on) { op(LINE_WIDTH); fl(w); } }
    public static void alphaFunc(int func, float ref) { if (on) { op(ALPHA_FUNC, func); fl(ref); } }
    public static void shade(boolean smooth) { if (on) op(SHADE, smooth ? 1 : 0); }
    public static void depthFunc(int func) { if (on) op(DEPTH_FUNC, func); }
    /** GlStateManager.cullFace: which faces GL_CULL_FACE culls (the replay's attributes put it back afterwards) */
    public static void cullFace(int mode) { if (on) op(CULL_FACE, mode); }
    public static void polygonOffset(float factor, float units) { if (on) { op(POLYGON_OFFSET); fl(factor, units); } }
    public static void text(String s, float x, float y, int color, boolean shadow) {
        if (on) { op(TEXT, str(s), shadow ? 1 : 0, color); fl(x, y); }
    }

    /** RenderItem.renderItem(stack, transform) in the world: the engine draws its model of the item (xf: its XFS_*
     *  transform slot, -1 none) at the current matrix */
    public static void item(int engineId, int damage, int xf) { if (on && engineId > 0) op(ITEM, engineId, damage, xf); }

    /** GlStateManager.matrixMode: GL_MODELVIEW (5888) or GL_TEXTURE (5890) - an enchantment glint scrolls the latter */
    public static void matrixMode(int mode) { if (on) op(MATRIX_MODE, mode); }
    public static void loadIdentity() { if (on) op(LOAD_IDENTITY); }

    /** TileEntitySkullRenderer.renderSkull: the engine's skull model (a head a mob wears, LayerCustomHead) */
    public static void skull(float x, float y, float z, int facing, float rotation, int type, float anim) {
        if (on) { op(SKULL, type, facing); fl(x, y, z, rotation, anim); }
    }

    /** GlStateManager.setFog / setFogStart / setFogEnd / setFogDensity in a recorded pass (0 / negative: unchanged) */
    public static void fog(int mode, float start, float end, float density) { if (on) { op(FOG, mode); fl(start, end, density); } }

    /** BlockRendererDispatcher.renderBlockBrightness: the engine draws its model of the state at the current matrix */
    public static void block(int id, int meta, float brightness) { if (on && id > 0) { op(BLOCK, id, meta); fl(brightness); } }

    /** a batch of vertices: mode is GL's (0 points .. 7 quads), fmt the VF_* layout, data n vertices of it */
    public static void vertices(int mode, int fmt, int n, float[] data, int count) {
        if (!on || n <= 0) return;
        op(DRAW, mode, fmt, n);
        if (nf + count > f.length) f = java.util.Arrays.copyOf(f, Math.max(f.length * 2, nf + count));
        System.arraycopy(data, 0, f, nf, count);
        nf += count;
    }

    /* ---- display lists (GlStateManager.glNewList / callList, GL11's): a list is a recording of its own, which a
     * call appends to the current one. ModelRenderer compiles its boxes into one the first time it renders, so every
     * vanilla ModelBase - a chest's lid, a boat - draws through here. */

    /** the int arguments each op carries (the floats follow in f in the same order) */
    private static final int[] ARGS = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 0, 1, 1, 1, 0, 3, 3, 3, 2, 1, 0, 2, 1, 1};

    private static final class DisplayList { int[] ops; float[] f; String[] strings; }
    private static final java.util.Map<Integer, DisplayList> LISTS = new java.util.HashMap<>();
    private static int nextList = 1;

    /** what a list's compilation interrupted: the recording in progress, and whether it was on */
    private static int[] savedOps; private static float[] savedF; private static int savedNops, savedNf;
    private static List<String> savedStrings; private static boolean savedOn;
    private static int compiling = -1, compileMode;

    public static synchronized int genLists(int range) { int id = nextList; nextList += Math.max(1, range); return id; }

    public static void deleteLists(int list, int range) { for (int i = 0; i < range; i++) LISTS.remove(list + i); }

    public static void newList(int list, int mode) {
        if (compiling >= 0) endList();
        savedOps = ops; savedF = f; savedNops = nops; savedNf = nf; savedStrings = new ArrayList<>(strings); savedOn = on;
        ops = new int[256]; f = new float[1024]; nops = nf = 0; strings.clear();
        on = true;
        compiling = list;
        compileMode = mode;
    }

    public static void endList() {
        if (compiling < 0) return;
        DisplayList d = new DisplayList();
        d.ops = java.util.Arrays.copyOf(ops, nops);
        d.f = java.util.Arrays.copyOf(f, nf);
        d.strings = strings.toArray(new String[0]);
        LISTS.put(compiling, d);
        int list = compiling;
        compiling = -1;
        ops = savedOps; f = savedF; nops = savedNops; nf = savedNf;
        strings.clear(); strings.addAll(savedStrings);
        on = savedOn;
        savedOps = null; savedF = null; savedStrings = null;
        if (compileMode == 4865) callList(list);   // GL_COMPILE_AND_EXECUTE
    }

    public static void callList(int list) {
        DisplayList d = LISTS.get(list);
        if (!on || d == null) return;
        int base = strings.size();
        for (String s : d.strings) strings.add(s);
        int start = nops;
        op(d.ops);
        for (int i = start; i < nops; ) {
            int code = ops[i];
            if (code == BIND || code == TEXT) ops[i + 1] += base;
            i += 1 + (code >= 0 && code < ARGS.length ? ARGS[code] : 0);
        }
        fl(d.f);
    }

    /** a recording of its own (a mod's sky or weather renderer, slopcraft.forge.client.Sky): {ops, f, strings, FALSE} */
    static Object[] record(Runnable r) {
        int[] savedOps = ops; float[] savedF = f; int sn = nops, sf = nf; List<String> ss = new ArrayList<>(strings); boolean son = on;
        ops = new int[256]; f = new float[1024]; nops = nf = 0; strings.clear();
        on = true;
        try { r.run(); }
        finally {
            on = son;
        }
        Object[] out = {java.util.Arrays.copyOf(ops, nops), java.util.Arrays.copyOf(f, nf), strings.toArray(new String[0]), Boolean.FALSE};
        ops = savedOps; f = savedF; nops = sn; nf = sf; strings.clear(); strings.addAll(ss);
        return out;
    }

    /** the engine's XFS_* transform slot (render_mobs.h) as the perspective it is */
    static net.minecraft.client.renderer.block.model.ItemCameraTransforms.TransformType transformType(int slot) {
        switch (slot) {
            case 0: return net.minecraft.client.renderer.block.model.ItemCameraTransforms.TransformType.GUI;
            case 1: return net.minecraft.client.renderer.block.model.ItemCameraTransforms.TransformType.GROUND;
            case 2: return net.minecraft.client.renderer.block.model.ItemCameraTransforms.TransformType.FIXED;
            case 3: return net.minecraft.client.renderer.block.model.ItemCameraTransforms.TransformType.THIRD_PERSON_RIGHT_HAND;
            case 4: return net.minecraft.client.renderer.block.model.ItemCameraTransforms.TransformType.FIRST_PERSON_RIGHT_HAND;
            case 5: return net.minecraft.client.renderer.block.model.ItemCameraTransforms.TransformType.HEAD;
            case 6: return net.minecraft.client.renderer.block.model.ItemCameraTransforms.TransformType.THIRD_PERSON_LEFT_HAND;
            case 7: return net.minecraft.client.renderer.block.model.ItemCameraTransforms.TransformType.FIRST_PERSON_LEFT_HAND;
            default: return net.minecraft.client.renderer.block.model.ItemCameraTransforms.TransformType.NONE;
        }
    }

    /** a Forge item whose model is builtin/entity (render_tile.c): its TileEntityItemStackRenderer's drawing, recorded
     *  on its own - the engine replays it at the matrix it set up for the item */
    static Object[] itemStack(byte[] stack, int slot) {
        int[] savedOps = ops; float[] savedF = f; int sn = nops, sf = nf; List<String> ss = new ArrayList<>(strings); boolean son = on;
        ops = new int[256]; f = new float[1024]; nops = nf = 0; strings.clear();
        on = true;
        net.minecraft.item.ItemStack s = null;
        try {
            s = slopcraft.forge.Bridge.stackFromNbt(stack);
            if (!s.isEmpty()) {
                // RenderItem.renderItem(stack, entity, transform, leftHanded) as Forge patched it: the model with the
                // stack's overrides (getItemModelWithOverrides) is asked for its perspective (handleCameraTransforms)
                // before the TileEntityItemStackRenderer runs - a model that remembers the stack or the perspective
                // there (Twilight Forest's trophies and critters) draws from what it remembered
                net.minecraft.client.renderer.block.model.IBakedModel m = Models.builtinModel(s);
                if (m != null) {
                    m = m.getOverrides().handleItemState(m, s, Minecraft.getMinecraft().world, Minecraft.getMinecraft().player);
                    if (m != null) m.handlePerspective(transformType(slot));
                }
                color(1.0F, 1.0F, 1.0F, 1.0F);
                enable(CAP_RESCALE_NORMAL);
                s.getItem().getTileEntityItemStackRenderer().renderByItem(s);
            }
        } catch (Throwable t) {
            net.minecraft.client.renderer.Tessellator.getInstance().getBuffer().sc_abandon();
            Class<?> k = s == null || s.isEmpty() ? net.minecraft.client.renderer.tileentity.TileEntityItemStackRenderer.class : s.getItem().getClass();
            if (FAILED.add(k)) {
                Host.log(1, "forge: the item renderer of " + (s == null ? "an item" : s.getItem().getRegistryName()) + " failed: " + t);
                Host.logThrowable(t);
            }
        }
        Object[] out = {java.util.Arrays.copyOf(ops, nops), java.util.Arrays.copyOf(f, nf), strings.toArray(new String[0]), Boolean.FALSE};
        ops = savedOps; f = savedF; nops = sn; nf = sf; strings.clear(); strings.addAll(ss); on = son;
        return out;
    }

    /* ---- the engine's pass (forge_ext.c) */

    /** the pass's recording: {int[] ops, float[] f, String[] strings, Boolean gui} (gui: GuiOps' layout) */
    private static volatile float lastPartial = 1.0F;
    /** Minecraft.getRenderPartialTicks: the partial tick of the frame being (or last) drawn */
    public static float sc_lastPartial() { return lastPartial; }

    static Object[] pass(int pass, float partial, int width, int height) {
        lastPartial = partial;
        if (pass == PASS_HUD) {
            GuiOps.sc_begin();
            try { hud(partial, width, height); }
            catch (Throwable t) { Host.log(1, "forge: drawing over the HUD failed: " + t); }
            Object[] g = GuiOps.sc_end();
            return new Object[] {g[0], new float[0], g[1], Boolean.TRUE};
        }
        on = true;
        nops = nf = 0;
        strings.clear();
        try {
            if (pass == PASS_TILES) tiles(partial);
            else world(partial);
        } catch (Throwable t) {
            Host.log(1, "forge: drawing in the world failed: " + t);
            Host.logThrowable(t);
        } finally {
            on = false;
        }
        if (DUMP && pass == PASS_TILES && nops > 0 && ++dumped % 50 == 0) dump();
        return new Object[] {java.util.Arrays.copyOf(ops, nops), java.util.Arrays.copyOf(f, nf), strings.toArray(new String[0]), Boolean.FALSE};
    }

    /* -Dslopcraft.forge.dumpDraw=true: one tiles pass's recording, op by op, in the log (a debugging aid) */
    private static final boolean DUMP = Boolean.getBoolean("slopcraft.forge.dumpDraw");
    private static int dumped;
    private static final String[] NAMES = {"?", "PUSH", "POP", "TRANSLATE", "ROTATE", "SCALE", "MULT_MATRIX", "COLOR", "BIND", "ENABLE",
        "DISABLE", "DEPTH_MASK", "BLEND_FUNC", "LINE_WIDTH", "ALPHA_FUNC", "SHADE", "DEPTH_FUNC", "POLYGON_OFFSET", "DRAW", "TEXT", "ITEM",
        "BLOCK", "MATRIX_MODE", "LOAD_IDENTITY", "SKULL", "FOG", "CULL_FACE"};
    private static final int[] FLOATS = {0, 0, 0, 3, 4, 3, 16, 4, 0, 0, 0, 0, 0, 1, 1, 0, 0, 2, -1, 2, 0, 1, 0, 0, 5, 3, 0};

    private static void dump() {
        StringBuilder sb = new StringBuilder("draw dump:");
        int fi = 0;
        for (int i = 0; i < nops; ) {
            int code = ops[i];
            if (code <= 0 || code >= NAMES.length) { sb.append(" <bad op ").append(code).append(">"); break; }
            sb.append("\n  ").append(NAMES[code]);
            int na = ARGS[code];
            for (int k = 1; k <= na && i + k < nops; k++) sb.append(' ').append(code == BIND || code == TEXT ? (k == 1 ? strings.get(ops[i + k]) : "" + ops[i + k]) : "" + ops[i + k]);
            int nfl = code == DRAW ? ops[i + 3] * (3 + ((ops[i + 2] & VF_TEX) != 0 ? 2 : 0) + ((ops[i + 2] & VF_COLOR) != 0 ? 4 : 0) + ((ops[i + 2] & VF_LIGHT) != 0 ? 2 : 0) + ((ops[i + 2] & VF_NORMAL) != 0 ? 3 : 0)) : FLOATS[code];
            if (code != DRAW) for (int k = 0; k < nfl && fi + k < nf; k++) sb.append(' ').append(f[fi + k]);
            else if (nfl > 0) { sb.append(" [" + nfl + "]"); for (int k = 0; k < Math.min(nfl, 40) && fi + k < nf; k++) sb.append(' ').append(f[fi + k]); }
            fi += nfl;
            i += 1 + na;
        }
        Host.log(0, sb.toString());
    }

    private static void post(net.minecraftforge.fml.common.eventhandler.Event e) {
        try { MinecraftForge.EVENT_BUS.post(e); }
        catch (Throwable t) { Host.log(1, "forge: a handler of " + e.getClass().getSimpleName() + " failed: " + t); }
    }

    private static void world(float partial) {
        post(new net.minecraftforge.client.event.RenderWorldLastEvent(null, partial));
    }

    private static void hud(float partial, int width, int height) {
        net.minecraft.client.gui.ScaledResolution res = new net.minecraft.client.gui.ScaledResolution(Minecraft.getMinecraft());
        net.minecraftforge.client.event.RenderGameOverlayEvent parent = new net.minecraftforge.client.event.RenderGameOverlayEvent(partial, res);
        post(new net.minecraftforge.client.event.RenderGameOverlayEvent.Post(parent, net.minecraftforge.client.event.RenderGameOverlayEvent.ElementType.ALL));
        java.util.ArrayList<String> left = new java.util.ArrayList<>(), right = new java.util.ArrayList<>();
        post(new net.minecraftforge.client.event.RenderGameOverlayEvent.Text(parent, left, right));
        // GuiIngameForge.renderHUDText: the lists down the left and right edges
        net.minecraft.client.gui.FontRenderer fr = Minecraft.getMinecraft().fontRenderer;
        for (int i = 0; i < left.size(); i++) if (left.get(i) != null) fr.drawStringWithShadow(left.get(i), 2, 2 + i * 10, 0xE0E0E0);
        for (int i = 0; i < right.size(); i++) {
            String s = right.get(i);
            if (s != null) fr.drawStringWithShadow(s, width - fr.getStringWidth(s) - 2, 2 + i * 10, 0xE0E0E0);
        }
    }

    /* the entities of a mod's own kind, as RenderManager.renderEntityStatic draws each: the Render the mod registered
     * for its class, at its interpolated position relative to the camera */
    private static final java.util.Set<Class<?>> FAILED_ENTITIES = new java.util.HashSet<>();

    @SuppressWarnings({"unchecked", "rawtypes"})
    private static void entities(World w, double[] cam, float partial) {
        int[] ids = slopcraft.forge.Engine.javaEntities();
        if (ids == null) ids = new int[0];
        if (ids.length == 0 && w.weatherEffects.isEmpty()) return;
        Minecraft mc = Minecraft.getMinecraft();
        net.minecraft.client.renderer.entity.RenderManager rm = mc.getRenderManager();
        rm.viewerPosX = cam[0]; rm.viewerPosY = cam[1]; rm.viewerPosZ = cam[2];
        rm.world = w;
        // RenderManager.cacheActiveRenderInfo: vanilla's own renderers (RenderSnowball's billboard) read the options,
        // and the front third-person view turns the viewer round
        rm.options = mc.gameSettings;
        if (mc.player != null) {
            rm.playerViewY = mc.player.rotationYaw + (mc.gameSettings != null && mc.gameSettings.thirdPersonView == 2 ? 180.0F : 0.0F);
            rm.playerViewX = mc.player.rotationPitch;
            rm.renderViewEntity = mc.player;
        }
        java.util.List<Entity> all = new java.util.ArrayList<>();
        for (int i = 0; i + 1 < ids.length; i += 2) {
            Entity e = slopcraft.forge.Peers.entity(w, ids[i], ids[i + 1]);
            if (e != null) all.add(e);
        }
        // RenderGlobal.renderEntities: the client world's weather effects (a mod's own: Twilight Forest's protection box)
        all.addAll(w.weatherEffects);
        for (Entity e : all) {
            net.minecraft.client.renderer.entity.Render r = rm.getEntityRenderObject(e);
            if (r == null) continue;
            double x = e.lastTickPosX + (e.posX - e.lastTickPosX) * partial - cam[0];
            double y = e.lastTickPosY + (e.posY - e.lastTickPosY) * partial - cam[1];
            double z = e.lastTickPosZ + (e.posZ - e.lastTickPosZ) * partial - cam[2];
            float yaw = e.prevRotationYaw + (e.rotationYaw - e.prevRotationYaw) * partial;
            try {
                color(1.0F, 1.0F, 1.0F, 1.0F);
                push();
                r.doRender(e, x, y, z, yaw, partial);
                pop();
            } catch (Throwable t) {
                pop();
                net.minecraft.client.renderer.Tessellator.getInstance().getBuffer().sc_abandon();
                if (FAILED_ENTITIES.add(e.getClass())) { Host.log(1, "forge: the renderer of " + e.getClass().getName() + " failed: " + t); Host.logThrowable(t); }
            }
        }
    }

    /* the particles a mod made (ParticleManager.addEffect), camera-facing at the camera's position */
    private static void particles(Minecraft mc, double[] cam, float partial) {
        if (mc.effectRenderer == null || mc.player == null) return;
        net.minecraft.client.particle.Particle.interpPosX = cam[0];
        net.minecraft.client.particle.Particle.interpPosY = cam[1];
        net.minecraft.client.particle.Particle.interpPosZ = cam[2];
        try { mc.effectRenderer.renderParticles(mc.player, partial); }
        catch (Throwable t) { if (FAILED.add(net.minecraft.client.particle.Particle.class)) Host.log(1, "forge: drawing the mods' particles failed: " + t); }
    }

    /* the tile entity renderers of the client's world, as TileEntityRendererDispatcher.render does for each */
    private static final java.util.Set<Class<?>> FAILED = new java.util.HashSet<>();

    @SuppressWarnings({"unchecked", "rawtypes"})
    private static void tiles(float partial) {
        Minecraft mc = Minecraft.getMinecraft();
        World w = mc.world;
        if (w == null) return;
        double[] cam = wired ? nViewPos(partial) : null;
        if (cam == null) return;
        entities(w, cam, partial);
        particles(mc, cam, partial);
        if (!TileRenderers.any()) return;
        net.minecraft.client.renderer.tileentity.TileEntityRendererDispatcher d = net.minecraft.client.renderer.tileentity.TileEntityRendererDispatcher.instance;
        net.minecraft.client.renderer.tileentity.TileEntityRendererDispatcher.staticPlayerX = cam[0];
        net.minecraft.client.renderer.tileentity.TileEntityRendererDispatcher.staticPlayerY = cam[1];
        net.minecraft.client.renderer.tileentity.TileEntityRendererDispatcher.staticPlayerZ = cam[2];
        d.world = w;
        d.fontRenderer = mc.fontRenderer;               // TileEntityRendererDispatcher.prepare
        d.renderEngine = mc.getTextureManager();
        if (mc.player != null) { d.entityYaw = mc.player.rotationYaw; d.entityPitch = mc.player.rotationPitch; d.entity = mc.player; }
        for (TileEntity te : new ArrayList<>(w.loadedTileEntityList)) {
            TileEntitySpecialRenderer r = TileRenderers.of(te.getClass());
            if (r == null || te.isInvalid()) continue;
            double dx = te.getPos().getX() - cam[0], dy = te.getPos().getY() - cam[1], dz = te.getPos().getZ() - cam[2];
            if (dx * dx + dy * dy + dz * dz >= te.getMaxRenderDistanceSquared() && !r.isGlobalRenderer(te)) continue;
            try {
                r.render(te, dx, dy, dz, partial, -1, 1.0F);
            } catch (Throwable t) {
                net.minecraft.client.renderer.Tessellator.getInstance().getBuffer().sc_abandon();
                if (FAILED.add(te.getClass())) { Host.log(1, "forge: the renderer of " + te.getClass().getName() + " failed: " + t); Host.logThrowable(t); }
            }
        }
    }
}

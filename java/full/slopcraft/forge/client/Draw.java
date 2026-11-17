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
import net.minecraftforge.client.event.RenderGameOverlayEvent.ElementType;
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
        LOAD_IDENTITY = 23, SKULL = 24, FOG = 25, CULL_FACE = 26, TEX_ENV = 27, TEX_ENV_COLOR = 28, FOGI = 29,
        PUSH_ATTRIB = 30, POP_ATTRIB = 31, LOAD_MATRIX = 32, CLEAR = 33, BLEND_COLOR = 34, BLEND_EQUATION = 35, FOGF = 36,
        FOGV = 37, STD_LIGHTING = 38, NORMAL = 39, ACTIVE_TEXTURE = 40, MULTI_TEX_COORD = 41, LIGHTMAP = 42, BLEND_FUNC_SEPARATE = 43, CALL_GL_LIST = 44;
    public static final int CAP_BLEND = 1, CAP_TEXTURE = 2, CAP_DEPTH = 3, CAP_CULL = 4, CAP_LIGHTING = 5, CAP_ALPHA = 6,
        CAP_FOG = 7, CAP_RESCALE_NORMAL = 8, CAP_POLYGON_OFFSET = 9, CAP_COLOR_MATERIAL = 10, CAP_NORMALIZE = 11;
    public static final int VF_TEX = 1, VF_COLOR = 2, VF_LIGHT = 4, VF_NORMAL = 8;
    static final int PASS_TILES = 0, PASS_WORLD = 1, PASS_HUD = 2;

    static volatile boolean wired;
    static native double[] nViewPos(float partial);
    /** glGetFloatv(pname) of the engine's GL as it stands (the client thread, a context current): 16 values */
    static native float[] nGetFloat(int pname);
    /** a mod's own texture's pixels into the engine (Textures) */

    private static boolean on;
    private static int[] ops = new int[1024];
    private static int nops;
    private static float[] f = new float[4096];
    private static int nf;
    private static final List<String> strings = new ArrayList<>();

    public static boolean recording() { return on; }

    /** a recording the engine replays where it is made (a world pass, an item's renderer), which a mod's own GL call
     *  may split (GLBridge.flush); not one kept for later (a display list, a sky) */
    private static boolean flushable;

    /** what is recorded so far, taken out to be drawn now ({ops, f, strings}, or null for nothing) */
    public static Object[] sc_takeChunk() {
        if (!on || !flushable || compiling >= 0 || nops == 0) return null;
        Object[] r = {java.util.Arrays.copyOf(ops, nops), java.util.Arrays.copyOf(f, nf), strings.toArray(new String[0])};
        nops = nf = 0;
        strings.clear();
        return r;
    }

    private static void op(int... v) {
        if (compiling >= 0 && v.length > 0 && v[0] != CALL_GL_LIST) GLBridge.after();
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
    public static void push() { if (on) { op(PUSH); track(PUSH, null); } }
    public static void pop() { if (on) { op(POP); track(POP, null); } }
    public static void translate(float x, float y, float z) { if (on) { op(TRANSLATE); fl(x, y, z); track(TRANSLATE, new float[] {x, y, z}); } }
    public static void rotate(float a, float x, float y, float z) { if (on) { op(ROTATE); fl(a, x, y, z); track(ROTATE, new float[] {a, x, y, z}); } }
    public static void scale(float x, float y, float z) { if (on) { op(SCALE); fl(x, y, z); track(SCALE, new float[] {x, y, z}); } }
    /** glOrtho / glFrustum: the current matrix times the projection they make (as GL multiplies it) */
    public static void ortho(double l, double r, double b, double t, double n, double f) { multMatrix(orthoMatrix(l, r, b, t, n, f)); }
    /** glOrtho's matrix, column-major */
    public static float[] orthoMatrix(double l, double r, double b, double t, double n, double f) {
        return new float[] {(float) (2 / (r - l)), 0, 0, 0, 0, (float) (2 / (t - b)), 0, 0, 0, 0, (float) (-2 / (f - n)), 0,
                            (float) (-(r + l) / (r - l)), (float) (-(t + b) / (t - b)), (float) (-(f + n) / (f - n)), 1};
    }
    public static void frustum(double l, double r, double b, double t, double n, double f) {
        multMatrix(new float[] {(float) (2 * n / (r - l)), 0, 0, 0, 0, (float) (2 * n / (t - b)), 0, 0,
                                (float) ((r + l) / (r - l)), (float) ((t + b) / (t - b)), (float) (-(f + n) / (f - n)), -1,
                                0, 0, (float) (-2 * f * n / (f - n)), 0});
    }
    public static void multMatrix(float[] m16) {
        if (on && m16 != null && m16.length >= 16) { float[] m = java.util.Arrays.copyOf(m16, 16); op(MULT_MATRIX); fl(m); track(MULT_MATRIX, m); }
    }
    public static void color(float r, float g, float b, float a) { if (on) { op(COLOR); fl(r, g, b, a); } }
    public static void bind(String location) { if (on) op(BIND, str(location)); }
    public static void enable(int cap) { if (on) op(ENABLE, cap); else if (GuiOps.recording()) guiCap(cap, true); }
    public static void disable(int cap) { if (on) op(DISABLE, cap); else if (GuiOps.recording()) guiCap(cap, false); }

    /** r4: a capability a screen's drawing turns on or off through a path of the world's (GL11.glEnable, a recorder) */
    private static void guiCap(int cap, boolean e) {
        switch (cap) {
            case CAP_BLEND: GuiOps.blend(e); break;
            case CAP_TEXTURE: GuiOps.texture(e); break;
            case CAP_DEPTH: GuiOps.capability(2929, e); break;
            case CAP_ALPHA: GuiOps.capability(3008, e); break;
            case CAP_CULL: GuiOps.capability(2884, e); break;
            case CAP_FOG: GuiOps.capability(2912, e); break;
            default: break;
        }
    }

    /* ---- the texture unit (GL13.glActiveTexture, OpenGlHelper.setActiveTexture): what a mod binds, enables and sets
     * the environment of is on the unit it made active, as in GL - the light map's (unit 1), or the third a hurt
     * mob's red flash is drawn with (RenderLivingBase.setBrightness) */
    private static int activeUnit = 33984;                 // GL_TEXTURE0
    public static void activeTexture(int unit) {
        if (unit < 33984 || unit > 33984 + 31) return;
        if (on && unit != activeUnit) op(ACTIVE_TEXTURE, unit);
        else if (GuiOps.recording() && unit != activeUnit) GuiOps.activeTexture(unit);   // r4: a screen's units too
        activeUnit = unit;
    }
    public static boolean unit0() { return activeUnit == 33984; }
    /** the active texture unit, 0 for GL_TEXTURE0 */
    public static int activeUnitIndex() { return activeUnit - 33984; }

    /* ---- the light map (EntityRenderer.enableLightmap / disableLightmap: the engine's light map texture on unit 1,
     * the coordinates 0..240 mapped onto its texels) and the coordinates a vertex without its own takes
     * (OpenGlHelper.setLightmapTextureCoords: glMultiTexCoord2f on a unit - a glowing layer's full brightness, the
     * light of the block an entity or tile entity stands in) */
    public static void lightmap(boolean enable) { if (on) op(LIGHTMAP, enable ? 1 : 0); else if (GuiOps.recording()) GuiOps.lightmap(enable); }
    public static void multiTexCoord(int unit, float s, float t) {
        if (on) { op(MULTI_TEX_COORD, unit); fl(s, t); }
        else if (GuiOps.recording()) GuiOps.multiTexCoord(unit, s, t);
    }

    /* ---- state the replay sets (mods_draw.c): the texture environment, fog parameters, the attribute stack, cull
     * face, a loaded matrix, clears, the blend colour and equation */
    public static void texEnv(int target, int pname, int param) { if (on) op(TEX_ENV, target, pname, param); }
    public static void texEnvColor(int target, int pname, java.nio.FloatBuffer b) {
        if (!on || b == null || b.remaining() < 4) return;
        int at = b.position();
        op(TEX_ENV_COLOR, target, pname);
        fl(b.get(at), b.get(at + 1), b.get(at + 2), b.get(at + 3));
    }
    public static void fogi(int pname, int param) {
        if (on) op(FOGI, pname, param);
        else if (GuiOps.recording()) GuiOps.fogi(pname, param);      // r4: a screen's fog
        else Sky.fogi(pname, param);
    }
    public static void fogf(int pname, float param) { if (on) { op(FOGF, pname); fl(param); } else if (GuiOps.recording()) GuiOps.fogf(pname, param); }
    public static void fogv(int pname, java.nio.FloatBuffer b) {
        if (b == null || b.remaining() < 1) return;
        if (!on && GuiOps.recording()) {
            int at = b.position(), n = Math.min(4, b.remaining());
            GuiOps.fogv(pname, b.get(at), n > 1 ? b.get(at + 1) : 0.0F, n > 2 ? b.get(at + 2) : 0.0F, n > 3 ? b.get(at + 3) : 0.0F);
            return;
        }
        if (!on) return;
        int at = b.position(), n = Math.min(4, b.remaining());
        op(FOGV, pname);
        fl(b.get(at), n > 1 ? b.get(at + 1) : 0.0F, n > 2 ? b.get(at + 2) : 0.0F, n > 3 ? b.get(at + 3) : 0.0F);
    }
    public static void pushAttrib(int mask) { if (on) op(PUSH_ATTRIB, mask); }
    public static void popAttrib() { if (on) op(POP_ATTRIB); }
    public static void clear(int mask) { if (on) op(CLEAR, mask); }
    public static void blendColor(float r, float g, float b, float a) { if (on) { op(BLEND_COLOR); fl(r, g, b, a); } }
    public static void blendEquation(int mode) { if (on) op(BLEND_EQUATION, mode); }
    public static void loadMatrix(java.nio.FloatBuffer b) {
        if (!on || b == null || b.remaining() < 16) return;
        float[] m = new float[16];
        for (int i = 0; i < 16; i++) m[i] = b.get(b.position() + i);
        op(LOAD_MATRIX);
        fl(m);
        track(LOAD_MATRIX, m);
    }

    /* ---- glGetFloat: the modelview a recording has made so far - the engine's at the start of the replay (the
     * camera, or the tile entity's or item's place) times what the recording did since - and anything else as the
     * engine's GL has it */
    private static float[] mv = identity();
    private static boolean mvAbsolute;                     // after a loaded matrix: mv is the whole modelview
    private static final java.util.ArrayDeque<Object[]> MV_STACK = new java.util.ArrayDeque<>();
    private static int matrixMode = 5888;                  // GL_MODELVIEW

    static float[] identity() { float[] m = new float[16]; m[0] = m[5] = m[10] = m[15] = 1.0F; return m; }

    /** a * b, column-major (GL's) */
    static float[] mul(float[] a, float[] b) {
        float[] r = new float[16];
        for (int c = 0; c < 4; c++)
            for (int row = 0; row < 4; row++) {
                float v = 0.0F;
                for (int k = 0; k < 4; k++) v += a[k * 4 + row] * b[c * 4 + k];
                r[c * 4 + row] = v;
            }
        return r;
    }

    private static void resetTracking() { mv = identity(); mvAbsolute = false; MV_STACK.clear(); matrixMode = 5888; activeUnit = 33984; GLTextures.resetBound(); }

    /** the modelview tracking of one recorded matrix op (texture-matrix ops leave it alone) */
    private static void track(int code, float[] a) {
        if (code == MATRIX_MODE) { matrixMode = (int) a[0]; return; }
        if (matrixMode != 5888) return;
        switch (code) {
            case PUSH: if (MV_STACK.size() < 64) MV_STACK.push(new Object[] {mv.clone(), mvAbsolute}); break;
            case POP: if (!MV_STACK.isEmpty()) { Object[] t = MV_STACK.pop(); mv = (float[]) t[0]; mvAbsolute = (Boolean) t[1]; } break;
            case TRANSLATE: { float[] t = identity(); t[12] = a[0]; t[13] = a[1]; t[14] = a[2]; mv = mul(mv, t); break; }
            case SCALE: { float[] t = identity(); t[0] = a[0]; t[5] = a[1]; t[10] = a[2]; mv = mul(mv, t); break; }
            case ROTATE: {
                double len = Math.sqrt(a[1] * a[1] + a[2] * a[2] + a[3] * a[3]);
                if (len == 0.0) break;
                float x = (float) (a[1] / len), y = (float) (a[2] / len), z = (float) (a[3] / len);
                float c = (float) Math.cos(Math.toRadians(a[0])), s = (float) Math.sin(Math.toRadians(a[0])), ic = 1.0F - c;
                float[] t = {x * x * ic + c, y * x * ic + z * s, x * z * ic - y * s, 0,
                             x * y * ic - z * s, y * y * ic + c, y * z * ic + x * s, 0,
                             x * z * ic + y * s, y * z * ic - x * s, z * z * ic + c, 0,
                             0, 0, 0, 1};
                mv = mul(mv, t);
                break;
            }
            case MULT_MATRIX: mv = mul(mv, a); break;
            case LOAD_MATRIX: mv = a.clone(); mvAbsolute = true; break;
            case LOAD_IDENTITY: mv = identity(); mvAbsolute = true; break;
            default: break;
        }
    }

    /** glGetFloatv into the buffer at its position (LWJGL's way: the position stays) */
    public static void getFloat(int pname, java.nio.FloatBuffer b) {
        float[] v;
        if (pname == 2982 && on) v = mvAbsolute ? mv : mul(engineFloat(2982), mv);   // GL_MODELVIEW_MATRIX
        else v = engineFloat(pname);
        if (b == null) return;
        for (int i = 0; i < v.length && b.position() + i < b.limit(); i++) b.put(b.position() + i, v[i]);
    }
    public static float getFloat1(int pname) { float[] v = new float[16]; getFloat(pname, java.nio.FloatBuffer.wrap(v)); return v[0]; }

    private static float[] engineFloat(int pname) {
        float[] v = null;
        try { if (wired) v = nGetFloat(pname); } catch (Throwable t) { v = null; }
        if (v == null) v = pname == 2982 || pname == 2983 || pname == 2984 ? identity() : new float[16];
        return v;
    }

    /** glGetString: what the layer's GL is (GLInfo: the engine's context, as far as the recording carries it) */
    public static String glString(int name) { return GLInfo.string(name); }
    public static void depthMask(boolean b) { if (on) op(DEPTH_MASK, b ? 1 : 0); }
    public static void blendFunc(int src, int dst) { if (on) op(BLEND_FUNC, src, dst); }
    public static void blendFuncSeparate(int src, int dst, int srcA, int dstA) { if (on) op(BLEND_FUNC_SEPARATE, src, dst, srcA, dstA); }
    public static void lineWidth(float w) { if (on) { op(LINE_WIDTH); fl(w); } }
    public static void alphaFunc(int func, float ref) { if (on) { op(ALPHA_FUNC, func); fl(ref); } }
    public static void shade(boolean smooth) { if (on) op(SHADE, smooth ? 1 : 0); }
    /** RenderHelper's lights: 0 off, 1 the standard item lighting at the current matrix, 2 the GUI's */
    public static void stdLighting(int kind) { if (on) op(STD_LIGHTING, kind); }
    /** GlStateManager.glNormal3f: the current normal */
    public static void normal(float x, float y, float z) { if (on) { op(NORMAL); fl(x, y, z); } }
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
    public static void matrixMode(int mode) { if (on) { op(MATRIX_MODE, mode); track(MATRIX_MODE, new float[] {mode}); } }
    /** glLoadIdentity of the current matrix: the modelview's is the identity, not the camera (a mod drawing into a
     *  framebuffer of its own sets its own view) */
    public static void loadIdentity() { if (on) { op(LOAD_IDENTITY); track(LOAD_IDENTITY, null); } }

    /** TileEntitySkullRenderer.renderSkull: the engine's skull model (a head a mob wears, LayerCustomHead) */
    public static void skull(float x, float y, float z, int facing, float rotation, int type, float anim) {
        if (on) { op(SKULL, type, facing); fl(x, y, z, rotation, anim); }
    }

    /** GlStateManager.setFog / setFogStart / setFogEnd / setFogDensity in a recorded pass (0 / negative: unchanged) */
    public static void fog(int mode, float start, float end, float density) { if (on) { op(FOG, mode); fl(start, end, density); } }

    /** BlockRendererDispatcher.renderBlockBrightness: the engine draws its model of the state at the current matrix */
    public static void block(int id, int meta, float brightness) { if (on && id > 0) { op(BLOCK, id, meta); fl(brightness); track(ROTATE, new float[] {90.0F, 0.0F, 1.0F, 0.0F}); } }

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
    private static final int[] ARGS = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 0, 1, 1, 1, 0, 3, 3, 3, 2, 1, 0, 2, 1, 1, 3, 2, 2, 1, 0, 0,
                                       1, 0, 1, 1, 1, 1, 0, 1, 1, 1, 4, 1};

    private static final class DisplayList { int[] ops; float[] f; String[] strings; int[] glLists; }
    private static final java.util.Map<Integer, DisplayList> LISTS = new java.util.HashMap<>();
    private static int nextList = 1;

    /** what a list's compilation interrupted: the recording in progress, and whether it was on */
    private static int[] savedOps; private static float[] savedF; private static int savedNops, savedNf;
    private static List<String> savedStrings; private static boolean savedOn;
    private static int compiling = -1, compileMode;

    public static synchronized int genLists(int range) { int id = nextList; nextList += Math.max(1, range); return id; }

    public static void deleteLists(int list, int range) { for (int i = 0; i < range; i++) forget(LISTS.remove(list + i)); }

    /** a list's GL display lists (its mod's own GL calls) deleted with it */
    private static void forget(DisplayList d) {
        if (d == null || d.glLists == null) return;
        for (int id : d.glLists) GLBridge.deleteList(id);
    }

    /* ---- a mod's own GL calls while it compiles a list (GLBridge.sync): they go into a GL display list of their own
     * - GL compiling what it compiles into lists and doing at once what it does not (a query, a buffer's data, a
     * framebuffer's binding) - which the recording calls in their place */
    private static final List<Integer> compiledGl = new ArrayList<>();
    public static boolean compilingList() { return compiling >= 0; }
    /** the GL list a raw call during the compilation goes into, opened (0: none could be) and called in its place */
    static int rawListOpen() {
        int id = GLBridge.listBegin();
        if (id != 0) { op(CALL_GL_LIST, id); compiledGl.add(id); }
        return id;
    }

    private static int vertexFloats(int fmt) {
        return 3 + ((fmt & VF_TEX) != 0 ? 2 : 0) + ((fmt & VF_COLOR) != 0 ? 4 : 0) + ((fmt & VF_LIGHT) != 0 ? 2 : 0) + ((fmt & VF_NORMAL) != 0 ? 3 : 0);
    }

    private static float[] savedMv; private static boolean savedMvAbs; private static java.util.ArrayDeque<Object[]> savedMvStack;

    public static void newList(int list, int mode) {
        if (compiling >= 0) endList();
        compiledGl.clear();
        savedMv = mv; savedMvAbs = mvAbsolute; savedMvStack = new java.util.ArrayDeque<>(MV_STACK);
        savedOps = ops; savedF = f; savedNops = nops; savedNf = nf; savedStrings = new ArrayList<>(strings); savedOn = on;
        ops = new int[256]; f = new float[1024]; nops = nf = 0; strings.clear();
        on = true;
        compiling = list;
        compileMode = mode;
    }

    public static void endList() {
        if (compiling < 0) return;
        GLBridge.after();
        DisplayList d = new DisplayList();
        d.ops = java.util.Arrays.copyOf(ops, nops);
        d.f = java.util.Arrays.copyOf(f, nf);
        d.strings = strings.toArray(new String[0]);
        if (!compiledGl.isEmpty()) {
            d.glLists = new int[compiledGl.size()];
            for (int i = 0; i < d.glLists.length; i++) d.glLists[i] = compiledGl.get(i);
            compiledGl.clear();
        }
        forget(LISTS.put(compiling, d));
        int list = compiling;
        compiling = -1;
        ops = savedOps; f = savedF; nops = savedNops; nf = savedNf;
        strings.clear(); strings.addAll(savedStrings);
        on = savedOn;
        savedOps = null; savedF = null; savedStrings = null;
        mv = savedMv == null ? mv : savedMv; mvAbsolute = savedMvAbs;
        if (savedMvStack != null) { MV_STACK.clear(); MV_STACK.addAll(savedMvStack); }
        if (compileMode == 4865) callList(list);   // GL_COMPILE_AND_EXECUTE
    }

    public static void callList(int list) {
        DisplayList d = LISTS.get(list);
        if (d != null && !on && GuiOps.recording()) { callListGui(d); return; }
        if (!on || d == null) return;
        int base = strings.size();
        for (String s : d.strings) strings.add(s);
        int start = nops;
        op(d.ops);
        int fi = 0;
        for (int i = start; i < nops; ) {
            int code = ops[i];
            if (code == BIND || code == TEXT) ops[i + 1] += base;
            int nfl = code == DRAW ? ops[i + 3] * vertexFloats(ops[i + 2]) : code >= 0 && code < FLOATS.length ? Math.max(0, FLOATS[code]) : 0;
            if (code == PUSH || code == POP || code == LOAD_IDENTITY) track(code, null);
            else if (code == MATRIX_MODE) track(code, new float[] {ops[i + 1]});
            else if ((code == TRANSLATE || code == ROTATE || code == SCALE || code == MULT_MATRIX || code == LOAD_MATRIX) && fi + nfl <= d.f.length)
                track(code, java.util.Arrays.copyOfRange(d.f, fi, fi + nfl));
            fi += nfl;
            i += 1 + (code >= 0 && code < ARGS.length ? ARGS[code] : 0);
        }
        fl(d.f);
    }

    /** a display list called on a screen or over the HUD (a model a screen draws: ModelRenderer compiles its boxes
     *  into one): its recording as the GUI drawing it is (GuiOps), what the GUI's replay draws - the matrices, the
     *  colour and texture, blending, the depth and alpha tests, the item lighting, vertices, text, a mod's own GL */
    private static void callListGui(DisplayList d) {
        float[] f = d.f;
        int fi = 0;
        for (int i = 0; i < d.ops.length; ) {
            int code = d.ops[i];
            if (code <= 0 || code >= ARGS.length) break;
            int na = ARGS[code];
            if (i + na >= d.ops.length) break;
            int a1 = na > 0 ? d.ops[i + 1] : 0;
            int nfl = code == DRAW ? d.ops[i + 3] * vertexFloats(d.ops[i + 2]) : Math.max(0, FLOATS[code]);
            if (fi + nfl > f.length) break;
            switch (code) {
                case PUSH: GuiOps.push(); break;
                case POP: GuiOps.pop(); break;
                case TRANSLATE: GuiOps.translate(f[fi], f[fi + 1], f[fi + 2]); break;
                case ROTATE: GuiOps.rotate(f[fi], f[fi + 1], f[fi + 2], f[fi + 3]); break;
                case SCALE: GuiOps.scale(f[fi], f[fi + 1], f[fi + 2]); break;
                case MULT_MATRIX: GuiOps.mult(java.util.Arrays.copyOfRange(f, fi, fi + 16)); break;
                case LOAD_MATRIX: GuiOps.loadIdentity(); GuiOps.mult(java.util.Arrays.copyOfRange(f, fi, fi + 16)); break;
                case LOAD_IDENTITY: GuiOps.loadIdentity(); break;
                case MATRIX_MODE: GuiOps.matrixMode(a1); break;
                case COLOR: GuiOps.color(f[fi], f[fi + 1], f[fi + 2], f[fi + 3]); break;
                case BIND: if (a1 >= 0 && a1 < d.strings.length) GuiOps.bind(d.strings[a1]); break;
                case ENABLE: case DISABLE: {
                    boolean e = code == ENABLE;
                    switch (a1) {
                        case CAP_BLEND: GuiOps.blend(e); break;
                        case CAP_TEXTURE: GuiOps.texture(e); break;
                        case CAP_DEPTH: GuiOps.capability(2929, e); break;
                        case CAP_ALPHA: GuiOps.capability(3008, e); break;
                        case CAP_CULL: GuiOps.capability(2884, e); break;
                        default: break;
                    }
                    break;
                }
                case DEPTH_MASK: GuiOps.depthMask(a1 != 0); break;
                case DEPTH_FUNC: GuiOps.depthFunc(a1); break;
                case BLEND_FUNC: GuiOps.blendFunc(a1, d.ops[i + 2]); break;
                case BLEND_FUNC_SEPARATE: GuiOps.blendFuncSeparate(a1, d.ops[i + 2], d.ops[i + 3], d.ops[i + 4]); break;
                case ALPHA_FUNC: GuiOps.alphaFunc(a1, f[fi]); break;
                case CLEAR: GuiOps.clear(a1); break;
                case STD_LIGHTING: GuiOps.stdLighting(a1); break;
                case DRAW: GuiOps.vertices(d.ops[i + 1], d.ops[i + 2], d.ops[i + 3], java.util.Arrays.copyOfRange(f, fi, fi + nfl), nfl); break;
                case TEXT: if (a1 >= 0 && a1 < d.strings.length) GuiOps.text(d.strings[a1], f[fi], f[fi + 1], d.ops[i + 3], d.ops[i + 2] != 0); break;
                case CALL_GL_LIST: GuiOps.callGlList(a1); break;
                // r4: the units, the light map and the fog, as a screen's own drawing has them
                case ACTIVE_TEXTURE: GuiOps.activeTexture(a1); break;
                case LIGHTMAP: GuiOps.lightmap(a1 != 0); break;
                case MULTI_TEX_COORD: GuiOps.multiTexCoord(a1, f[fi], f[fi + 1]); break;
                case FOG: GuiOps.fog(a1, f[fi], f[fi + 1], f[fi + 2]); break;
                case FOGI: GuiOps.fogi(a1, d.ops[i + 2]); break;
                case FOGF: GuiOps.fogf(a1, f[fi]); break;
                case FOGV: GuiOps.fogv(a1, f[fi], f[fi + 1], f[fi + 2], f[fi + 3]); break;
                default: break;
            }
            fi += nfl;
            i += 1 + na;
        }
    }

    /** a recording of its own (a mod's sky or weather renderer, slopcraft.forge.client.Sky): {ops, f, strings, FALSE} */
    static Object[] record(Runnable r) {
        int[] savedOps = ops; float[] savedF = f; int sn = nops, sf = nf; List<String> ss = new ArrayList<>(strings); boolean son = on;
        boolean sfl = flushable;
        ops = new int[256]; f = new float[1024]; nops = nf = 0; strings.clear();
        on = true;
        resetTracking();
        flushable = false;
        try { r.run(); }
        finally {
            on = son;
            flushable = sfl;
        }
        Object[] out = {java.util.Arrays.copyOf(ops, nops), java.util.Arrays.copyOf(f, nf), strings.toArray(new String[0]), Boolean.FALSE};
        ops = savedOps; f = savedF; nops = sn; nf = sf; strings.clear(); strings.addAll(ss);
        return out;
    }

    /** a recording of what r draws, which the engine replays at once where it asked for it - at the GL matrix it has
     *  there, a mod's own GL calls splitting it (RenderHooks: a player's layers, a render event's handlers):
     *  {ops, f, strings, FALSE} */
    static Object[] recordHere(Runnable r) {
        int[] savedOps = ops; float[] savedF = f; int sn = nops, sf = nf; List<String> ss = new ArrayList<>(strings); boolean son = on;
        boolean sfl = flushable;
        int savedUnit = activeUnit;
        ops = new int[256]; f = new float[1024]; nops = nf = 0; strings.clear();
        on = true;
        resetTracking();
        flushable = true;
        try { r.run(); }
        catch (Throwable t) {
            net.minecraft.client.renderer.Tessellator.getInstance().getBuffer().sc_abandon();
            if (FAILED.add(r.getClass())) { Host.log(1, "forge: drawing for the engine failed: " + t); Host.logThrowable(t); }
        }
        Object[] out = {java.util.Arrays.copyOf(ops, nops), java.util.Arrays.copyOf(f, nf), strings.toArray(new String[0]), Boolean.FALSE};
        ops = savedOps; f = savedF; nops = sn; nf = sf; strings.clear(); strings.addAll(ss); on = son; flushable = sfl;
        activeUnit = savedUnit;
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

    private static int itemRendererDepth;

    /** a built-in item model is being drawn (itemStack): RenderItem.renderItem(stack, model) draws as vanilla's */
    public static boolean inItemRenderer() { return itemRendererDepth > 0; }

    /** a Forge item whose model is builtin/entity (render_tile.c): its TileEntityItemStackRenderer's drawing, recorded
     *  on its own - the engine replays it at the matrix it set up for the item */
    static Object[] itemStack(byte[] stack, int slot) {
        int[] savedOps = ops; float[] savedF = f; int sn = nops, sf = nf; List<String> ss = new ArrayList<>(strings); boolean son = on;
        boolean sfl = flushable;
        ops = new int[256]; f = new float[1024]; nops = nf = 0; strings.clear();
        on = true;
        resetTracking();
        flushable = true;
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
                net.minecraft.client.renderer.RenderItem ri = Minecraft.getMinecraft().getRenderItem();
                if (m != null && ri != null && ri.getClass() != net.minecraft.client.renderer.RenderItem.class) {
                    // a mod's RenderItem (CodeChicken Lib's CCRenderItem) in Minecraft's: under Forge every item is
                    // drawn through it, renderItem(stack, model) - where it draws the models it draws itself (an
                    // IItemRenderer: Avaritia's halo and cosmic items) and hands the rest back to vanilla's. The
                    // engine's matrix is vanilla's after renderItem's translate(-0.5), which that call makes again.
                    itemRendererDepth++;
                    try {
                        net.minecraft.client.renderer.GlStateManager.pushMatrix();
                        net.minecraft.client.renderer.GlStateManager.translate(0.5F, 0.5F, 0.5F);
                        // with the block atlas bound, as vanilla's renderItemModel binds it before renderItem: a
                        // renderer that draws baked quads takes it for granted (Avaritia's cosmic items)
                        Minecraft.getMinecraft().getTextureManager().bindTexture(net.minecraft.client.renderer.texture.TextureMap.LOCATION_BLOCKS_TEXTURE);
                        ri.renderItem(s, m);
                        net.minecraft.client.renderer.GlStateManager.popMatrix();
                    } finally {
                        itemRendererDepth--;
                    }
                } else {
                    color(1.0F, 1.0F, 1.0F, 1.0F);
                    enable(CAP_RESCALE_NORMAL);
                    s.getItem().getTileEntityItemStackRenderer().renderByItem(s);
                }
            }
        } catch (Throwable t) {
            net.minecraft.client.renderer.Tessellator.getInstance().getBuffer().sc_abandon();
            Class<?> k = s == null || s.isEmpty() ? net.minecraft.client.renderer.tileentity.TileEntityItemStackRenderer.class : s.getItem().getClass();
            if (FAILED.add(k)) {
                Host.log(1, "forge: the item renderer of " + (s == null ? "an item" : s.getItem().getRegistryName()) + " failed: " + t);
                Host.logThrowable(t);
            }
        }
        // -Dslopcraft.forge.dumpItem=<registry name>: that built-in item's recording, once, in the log (a debugging aid)
        if (DUMP_ITEM != null && s != null && !s.isEmpty() && DUMP_ITEM.equals(String.valueOf(s.getItem().getRegistryName())) && DUMPED_ITEMS.add(slot)) dump();
        Object[] out = {java.util.Arrays.copyOf(ops, nops), java.util.Arrays.copyOf(f, nf), strings.toArray(new String[0]), Boolean.FALSE};
        ops = savedOps; f = savedF; nops = sn; nf = sf; strings.clear(); strings.addAll(ss); on = son; flushable = sfl;
        return out;
    }

    private static final String DUMP_ITEM = System.getProperty("slopcraft.forge.dumpItem");
    private static final java.util.Set<Integer> DUMPED_ITEMS = new java.util.HashSet<>();

    /* ---- the engine's pass (forge_ext.c) */

    /** the pass's recording: {int[] ops, float[] f, String[] strings, Boolean gui} (gui: GuiOps' layout) */
    private static volatile float lastPartial = 1.0F;
    /** Minecraft.getRenderPartialTicks: the partial tick of the frame being (or last) drawn */
    public static float sc_lastPartial() { return lastPartial; }

    static Object[] pass(int pass, float partial, int width, int height) {
        lastPartial = partial;
        Textures.flush();                           // what the mods' own textures changed since the last pass
        try { Minecraft.getMinecraft().sc_frame(partial); } catch (Throwable t) { /* no game object yet */ }
        if (pass == PASS_HUD) {
            GuiOps.sc_begin();
            try { hud(partial, width, height); }
            catch (Throwable t) { Host.log(1, "forge: drawing over the HUD failed: " + t); }
            Object[] g = GuiOps.sc_end();
            return new Object[] {g[0], new float[0], g[1], Boolean.TRUE};
        }
        on = true;
        flushable = true;
        nops = nf = 0;
        strings.clear();
        resetTracking();
        try {
            if (pass == PASS_TILES) {
                // the frame starts with the world's tile entities: FML's RenderTickEvent.START, as runGameLoop posts it
                // before the frame (a mod times its animations by it)
                post(new net.minecraftforge.fml.common.gameevent.TickEvent.RenderTickEvent(
                    net.minecraftforge.fml.common.gameevent.TickEvent.Phase.START, partial));
                tiles(partial);
            }
            else world(partial);
        } catch (Throwable t) {
            Host.log(1, "forge: drawing in the world failed: " + t);
            Host.logThrowable(t);
        } finally {
            on = false;
            flushable = false;
        }
        if (DUMP && pass == PASS_TILES && nops > 0 && ++dumped % 50 == 0) dump();
        return new Object[] {java.util.Arrays.copyOf(ops, nops), java.util.Arrays.copyOf(f, nf), strings.toArray(new String[0]), Boolean.FALSE};
    }

    /* -Dslopcraft.forge.dumpDraw=true: one tiles pass's recording, op by op, in the log (a debugging aid) */
    private static final boolean DUMP = Boolean.getBoolean("slopcraft.forge.dumpDraw");
    private static int dumped;
    private static final String[] NAMES = {"?", "PUSH", "POP", "TRANSLATE", "ROTATE", "SCALE", "MULT_MATRIX", "COLOR", "BIND", "ENABLE",
        "DISABLE", "DEPTH_MASK", "BLEND_FUNC", "LINE_WIDTH", "ALPHA_FUNC", "SHADE", "DEPTH_FUNC", "POLYGON_OFFSET", "DRAW", "TEXT", "ITEM",
        "BLOCK", "MATRIX_MODE", "LOAD_IDENTITY", "SKULL", "FOG", "CULL_FACE", "TEX_ENV", "TEX_ENV_COLOR", "FOGI", "PUSH_ATTRIB",
        "POP_ATTRIB", "LOAD_MATRIX", "CLEAR", "BLEND_COLOR", "BLEND_EQUATION", "FOGF", "FOGV", "STD_LIGHTING", "NORMAL",
        "ACTIVE_TEXTURE", "MULTI_TEX_COORD", "LIGHTMAP", "BLEND_FUNC_SEPARATE", "CALL_GL_LIST"};
    private static final int[] FLOATS = {0, 0, 0, 3, 4, 3, 16, 4, 0, 0, 0, 0, 0, 1, 1, 0, 0, 2, -1, 2, 0, 1, 0, 0, 5, 3, 0, 0, 4, 0, 0,
                                         0, 16, 0, 4, 0, 1, 4, 0, 3, 0, 2, 0, 0, 0};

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

    /** EVENT_BUS.post: true when a handler cancelled the event */
    private static boolean post(net.minecraftforge.fml.common.eventhandler.Event e) {
        try { return MinecraftForge.EVENT_BUS.post(e); }
        catch (Throwable t) { Host.log(1, "forge: a handler of " + e.getClass().getSimpleName() + " failed: " + t); return false; }
    }

    private static void world(float partial) {
        slopcraft.forge.Events.refreshClient();     // Minecraft.player before the client's first tick in a world
        post(new net.minecraftforge.client.event.RenderWorldLastEvent(null, partial));
    }

    /** the elements whose RenderGameOverlayEvent.Pre a handler cancelled in the last HUD pass, one bit per
     *  ElementType ordinal (the engine's HUD_EL_* are the same numbers); the engine leaves those out of the next
     *  frame's HUD (mods.c mods_event_render_overlay), as GuiIngameForge's "if (pre(type)) return;" leaves them out */
    private static int hudCancelled;
    public static int hudCancelledMask() { return hudCancelled; }

    /** RenderGameOverlayEvent.Pre and Post for one element of the HUD, as GuiIngameForge posts them around drawing it:
     *  no Post for a cancelled Pre. True when it was cancelled. */
    private static boolean element(net.minecraftforge.client.event.RenderGameOverlayEvent parent,
                                   net.minecraftforge.client.event.RenderGameOverlayEvent.ElementType type) {
        if (post(new net.minecraftforge.client.event.RenderGameOverlayEvent.Pre(parent, type))) {
            hudCancelled |= 1 << type.ordinal();
            return true;
        }
        post(new net.minecraftforge.client.event.RenderGameOverlayEvent.Post(parent, type));
        return false;
    }

    /* GuiIngameForge.renderGameOverlay's order: everything inside ALL, each element between its own Pre and Post,
     * and the heights of the bars stacked left and right of the hotbar (GuiIngameForge.left_height / right_height)
     * kept as it keeps them, which is where a mod draws over a bar (AppleSkin's saturation over the food bar) */
    private static void hud(float partial, int width, int height) {
        slopcraft.forge.Events.refreshClient();
        Minecraft mc = Minecraft.getMinecraft();
        net.minecraft.client.gui.ScaledResolution res = new net.minecraft.client.gui.ScaledResolution(mc);
        net.minecraftforge.client.event.RenderGameOverlayEvent parent = new net.minecraftforge.client.event.RenderGameOverlayEvent(partial, res);
        hudCancelled = 0;
        // renderGameOverlay: "if (pre(ALL)) return;" - none of the HUD, and no element's events
        if (post(new net.minecraftforge.client.event.RenderGameOverlayEvent.Pre(parent, ElementType.ALL))) {
            hudCancelled = 1 << ElementType.ALL.ordinal();
            hudTail(partial, res);
            return;
        }
        net.minecraftforge.client.GuiIngameForge.left_height = 39;
        net.minecraftforge.client.GuiIngameForge.right_height = 39;
        element(parent, ElementType.HELMET);
        element(parent, ElementType.PORTAL);
        element(parent, ElementType.HOTBAR);
        element(parent, ElementType.CROSSHAIRS);
        // GuiIngameForge.renderBossHealth: "if (pre(BOSSHEALTH)) return;", GuiBossOverlay.renderBossHealth's bars
        // (ForgeHooksClient.bossBarRenderPre / Post around each), post(BOSSHEALTH)
        bossAnswers = new int[0];
        if (post(new net.minecraftforge.client.event.RenderGameOverlayEvent.Pre(parent, ElementType.BOSSHEALTH))) {
            hudCancelled |= 1 << ElementType.BOSSHEALTH.ordinal();
        } else {
            bossBars(partial, res);
            post(new net.minecraftforge.client.event.RenderGameOverlayEvent.Post(parent, ElementType.BOSSHEALTH));
        }
        net.minecraft.entity.player.EntityPlayer player = mc.player;
        boolean bars = player != null && mc.playerController != null && mc.playerController.gameIsSurvivalOrAdventure();
        if (bars) {
            try {
                float max = player.getMaxHealth(), absorb = player.getAbsorptionAmount();
                int rows = net.minecraft.util.math.MathHelper.ceil((max + absorb) / 2.0F / 10.0F);
                int rowHeight = Math.max(10 - (rows - 2), 3);
                // (a cancelled element returns before it raises left_height / right_height, as in GuiIngameForge)
                if (!element(parent, ElementType.HEALTH)) {
                    net.minecraftforge.client.GuiIngameForge.left_height += rows * rowHeight;
                    if (rowHeight != 10) net.minecraftforge.client.GuiIngameForge.left_height += 10 - rowHeight;
                }
                if (!element(parent, ElementType.ARMOR) && player.getTotalArmorValue() > 0)
                    net.minecraftforge.client.GuiIngameForge.left_height += 10;
                if (!(player.getRidingEntity() instanceof net.minecraft.entity.EntityLivingBase)) {
                    if (!element(parent, ElementType.FOOD)) net.minecraftforge.client.GuiIngameForge.right_height += 10;
                }
                element(parent, ElementType.HEALTHMOUNT);
                if (!element(parent, ElementType.AIR) && player.getAir() < 300)
                    net.minecraftforge.client.GuiIngameForge.right_height += 10;
                element(parent, ElementType.EXPERIENCE);
            } catch (Throwable t) { Host.log(1, "forge: the HUD's bars: " + t); }
        }
        element(parent, ElementType.POTION_ICONS);
        element(parent, ElementType.SUBTITLES);
        // [luagui] GuiIngameForge.renderHUDText: the Text event is TEXT's Pre (no other is posted); the lists, each line
        // on its box (Gui.drawRect, -1873784752) and a null skipped without its row; Post(TEXT) cancelled or not; then
        // renderFPSGraph's FPS_GRAPH with the debug screen's lagometer
        java.util.ArrayList<String> left = new java.util.ArrayList<>(), right = new java.util.ArrayList<>();
        if (post(new net.minecraftforge.client.event.RenderGameOverlayEvent.Text(parent, left, right))) {
            hudCancelled |= 1 << ElementType.TEXT.ordinal();
        } else {
            net.minecraft.client.gui.FontRenderer fr = mc.fontRenderer;
            int top = 2;
            for (String msg : left) {
                if (msg == null) continue;
                net.minecraft.client.gui.Gui.drawRect(1, top - 1, 2 + fr.getStringWidth(msg) + 1, top + fr.FONT_HEIGHT - 1, -1873784752);
                fr.drawString(msg, 2, top, 14737632);
                top += fr.FONT_HEIGHT;
            }
            top = 2;
            for (String msg : right) {
                if (msg == null) continue;
                int w = fr.getStringWidth(msg), l = width - 2 - w;
                net.minecraft.client.gui.Gui.drawRect(l - 1, top - 1, l + w + 1, top + fr.FONT_HEIGHT - 1, -1873784752);
                fr.drawString(msg, l, top, 14737632);
                top += fr.FONT_HEIGHT;
            }
        }
        post(new net.minecraftforge.client.event.RenderGameOverlayEvent.Post(parent, ElementType.TEXT));
        if (mc.gameSettings.showDebugInfo && mc.gameSettings.showLagometer) element(parent, ElementType.FPS_GRAPH);
        // GuiIngameForge.renderChat: RenderGameOverlayEvent.Chat (its Pre, at the chat's corner: 0, height - 48), the
        // chat, then Post(CHAT) - with GuiNewChat's lines the engine's as they are drawn (r4: Quark's item icons read
        // them and the corner)
        try { mc.ingameGUI.getChatGUI().sc_refresh(); } catch (Throwable t) { Host.log(1, "forge: the chat's lines: " + t); }
        if (post(new net.minecraftforge.client.event.RenderGameOverlayEvent.Chat(parent, 0, height - 48)))
            hudCancelled |= 1 << ElementType.CHAT.ordinal();
        else
            post(new net.minecraftforge.client.event.RenderGameOverlayEvent.Post(parent, ElementType.CHAT));
        post(new net.minecraftforge.client.event.RenderGameOverlayEvent.Post(parent, ElementType.ALL));
        hudTail(partial, res);
    }

    /* [forgegui] GuiBossOverlay.renderBossHealth as Forge patches it, over the bars the engine's HUD drew this frame
     * (Engine.bossBars: the server's SPacketUpdateBossInfo bars, or the integrated world's own): for each, from y 12,
     * RenderGameOverlayEvent.BossInfo with the BossInfoClient, x, y and an increment of 10 + FONT_HEIGHT that a handler
     * may change; j += getIncrement(); RenderGameOverlayEvent.Post(BOSSINFO); and no more bars once j reaches a third
     * of the screen. Each bar's answer - cancelled (it is not drawn), its increment - is the engine's from the next
     * frame on (bossAnswers, mods.c mods_boss_answers), as a cancelled element's is. */
    private static int[] bossAnswers = new int[0];
    public static int[] bossAnswers() { return bossAnswers; }
    private static final java.util.Map<java.util.UUID, net.minecraft.client.gui.BossInfoClient> BOSS_INFOS = new java.util.HashMap<>();
    private static final java.util.Map<java.util.UUID, Float> BOSS_PERCENTS = new java.util.HashMap<>();

    private static void bossBars(float partial, net.minecraft.client.gui.ScaledResolution res) {
        Object[] r = slopcraft.forge.Engine.bossBars();
        if (r == null || r.length < 4) { BOSS_INFOS.clear(); BOSS_PERCENTS.clear(); return; }
        long[] u = (long[]) r[0];
        String[] names = (String[]) r[1];
        float[] pc = (float[]) r[2];
        int[] st = (int[]) r[3];
        int n = names.length;
        int[] answers = new int[n * 2];
        java.util.Set<java.util.UUID> live = new java.util.HashSet<>();
        Minecraft mc = Minecraft.getMinecraft();
        int w = res.getScaledWidth(), j = 12;
        for (int i = 0; i < n; i++) {
            answers[i * 2 + 1] = 10 + mc.fontRenderer.FONT_HEIGHT;
            if (j >= res.getScaledHeight() / 3) continue;   // (the loop's break: the engine draws none past it either)
            java.util.UUID id = new java.util.UUID(u[i * 2], u[i * 2 + 1]);
            live.add(id);
            net.minecraft.client.gui.BossInfoClient info;
            try { info = bossInfo(id, names[i], pc[i], st[i * 3], st[i * 3 + 1], st[i * 3 + 2]); }
            catch (Throwable t) { Host.log(1, "forge: a boss bar: " + t); continue; }
            int k = w / 2 - 91;
            net.minecraftforge.client.event.RenderGameOverlayEvent.BossInfo ev = new net.minecraftforge.client.event.RenderGameOverlayEvent.BossInfo(
                new net.minecraftforge.client.event.RenderGameOverlayEvent(partial, res), ElementType.BOSSINFO, info, k, j, 10 + mc.fontRenderer.FONT_HEIGHT);
            answers[i * 2] = post(ev) ? 1 : 0;
            answers[i * 2 + 1] = ev.getIncrement();
            j += ev.getIncrement();
            post(new net.minecraftforge.client.event.RenderGameOverlayEvent.Post(
                new net.minecraftforge.client.event.RenderGameOverlayEvent(partial, res), ElementType.BOSSINFO));
        }
        BOSS_INFOS.keySet().retainAll(live);
        BOSS_PERCENTS.keySet().retainAll(live);
        bossAnswers = answers;
    }

    /** the bar as GuiBossOverlay keeps it: a BossInfoClient made from SPacketUpdateBossInfo's ADD (the only way vanilla
     *  makes one), the same object for the same uuid from frame to frame with its fields set as the bar has them now */
    private static net.minecraft.client.gui.BossInfoClient bossInfo(java.util.UUID id, String name, float percent, int color,
                                                                    int overlay, int flags) throws java.io.IOException {
        net.minecraft.world.BossInfo.Color[] colors = net.minecraft.world.BossInfo.Color.values();
        net.minecraft.world.BossInfo.Overlay[] overlays = net.minecraft.world.BossInfo.Overlay.values();
        net.minecraft.world.BossInfo.Color c = colors[color >= 0 && color < colors.length ? color : 0];
        net.minecraft.world.BossInfo.Overlay o = overlays[overlay >= 0 && overlay < overlays.length ? overlay : 0];
        net.minecraft.client.gui.BossInfoClient info = BOSS_INFOS.get(id);
        // the engine has the name as getFormattedText gave it: its text, without the reset formatting ends with
        String text = name.endsWith("§r") ? name.substring(0, name.length() - 2) : name;
        if (info == null) {
            net.minecraft.network.PacketBuffer buf = new net.minecraft.network.PacketBuffer(io.netty.buffer.Unpooled.buffer());
            buf.writeUniqueId(id);
            buf.writeEnumValue(net.minecraft.network.play.server.SPacketUpdateBossInfo.Operation.ADD);
            buf.writeTextComponent(new net.minecraft.util.text.TextComponentString(text));
            buf.writeFloat(percent);
            buf.writeEnumValue(c);
            buf.writeEnumValue(o);
            buf.writeByte(flags & 7);
            net.minecraft.network.play.server.SPacketUpdateBossInfo p = new net.minecraft.network.play.server.SPacketUpdateBossInfo();
            p.readPacketData(buf);
            info = new net.minecraft.client.gui.BossInfoClient(p);
            BOSS_INFOS.put(id, info);
            BOSS_PERCENTS.put(id, percent);
            return info;
        }
        if (!name.equals(info.getName().getFormattedText()) && !text.equals(info.getName().getUnformattedText()))
            info.setName(new net.minecraft.util.text.TextComponentString(text));
        Float was = BOSS_PERCENTS.put(id, percent);   // (setPercent starts BossInfoClient's easing from where it is)
        if (was == null || was != percent) info.setPercent(percent);
        info.setColor(c);
        info.setOverlay(o);
        info.setDarkenSky((flags & 1) != 0);
        info.setPlayEndBossMusic((flags & 2) != 0);
        info.setCreateFog((flags & 4) != 0);
        return info;
    }

    /** what follows the HUD whether or not it was drawn */
    private static void hudTail(float partial, net.minecraft.client.gui.ScaledResolution res) {
        // RenderTickEvent.END, after the frame's HUD: what a mod draws in it is drawn over the HUD, as in vanilla
        post(new net.minecraftforge.fml.common.gameevent.TickEvent.RenderTickEvent(
            net.minecraftforge.fml.common.gameevent.TickEvent.Phase.END, partial));
        // the toasts a mod added (GuiToast.drawToast, as vanilla's frame draws them last)
        net.minecraft.client.gui.toasts.GuiToast toasts = Minecraft.getMinecraft().sc_toasts();
        if (toasts != null) {
            try { toasts.drawToast(res); }
            catch (Throwable t) { Host.log(1, "forge: a mod's toast failed: " + t); toasts.clear(); }
        }
    }

    /* the entities of a mod's own kind, as RenderManager.renderEntityStatic draws each: the Render the mod registered
     * for its class, at its interpolated position relative to the camera */
    private static final java.util.Set<Class<?>> FAILED_ENTITIES = new java.util.HashSet<>();

    @SuppressWarnings({"unchecked", "rawtypes"})
    private static void entities(World w, double[] cam, float partial) {
        Minecraft mc = Minecraft.getMinecraft();
        net.minecraft.client.renderer.entity.RenderManager rm = mc.getRenderManager();
        // RenderGlobal.renderEntities sets these every frame, whether or not anything of a mod's is drawn: a mod that
        // draws at RenderWorldLastEvent relative to the viewer (Neat's health bars) reads them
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
        rm.pointedEntity = mc.pointedEntity;     // RenderManager.cacheActiveRenderInfo: a mob's name tag shows when pointed at
        int[] ids = slopcraft.forge.Engine.javaEntities();
        if (ids == null) ids = new int[0];
        if (ids.length == 0 && w.weatherEffects.isEmpty()) return;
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
                // RenderManager.renderEntityStatic: the entity's light on the light map's unit (full brightness when it
                // burns), white
                int light = e.isBurning() ? 0xF000F0 : e.getBrightnessForRender();
                net.minecraft.client.renderer.OpenGlHelper.setLightmapTextureCoords(net.minecraft.client.renderer.OpenGlHelper.lightmapTexUnit,
                                                                                    light % 65536, light / 65536);
                color(1.0F, 1.0F, 1.0F, 1.0F);
                push();
                r.doRender(e, x, y, z, yaw, partial);
                r.doRenderShadowAndFire(e, x, y, z, yaw, partial);   // RenderManager.renderEntity, after doRender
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
        try {
            mc.effectRenderer.renderLitParticles(mc.player, partial);
            stdLighting(0);
            mc.effectRenderer.renderParticles(mc.player, partial);
        }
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
        // EntityRenderer.renderWorldPass around RenderGlobal.renderEntities: the standard item lighting, and the light
        // map on for the entities and tile entities, each drawn at its own light (setLightmapTextureCoords)
        stdLighting(1);
        mc.entityRenderer.enableLightmap();
        try {
            entities(w, cam, partial);
            tileEntities(mc, w, cam, partial);
            // then the particles, still with the light map: renderLitParticles under the item lighting, the rest
            // without it (each particle's vertices carry their own light map coordinates)
            particles(mc, cam, partial);
        } finally {
            stdLighting(0);
            mc.entityRenderer.disableLightmap();
        }
    }

    @SuppressWarnings({"unchecked", "rawtypes"})
    private static void tileEntities(Minecraft mc, World w, double[] cam, float partial) {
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
                // TileEntityRendererDispatcher.render(te, partialTicks, destroyStage): the item lighting, the light of
                // the tile entity's block on the light map's unit, white
                net.minecraft.client.renderer.RenderHelper.enableStandardItemLighting();
                int light = w.getCombinedLight(te.getPos(), 0);
                net.minecraft.client.renderer.OpenGlHelper.setLightmapTextureCoords(net.minecraft.client.renderer.OpenGlHelper.lightmapTexUnit,
                                                                                    light % 65536, light / 65536);
                color(1.0F, 1.0F, 1.0F, 1.0F);
                r.render(te, dx, dy, dz, partial, -1, 1.0F);
            } catch (Throwable t) {
                net.minecraft.client.renderer.Tessellator.getInstance().getBuffer().sc_abandon();
                if (FAILED.add(te.getClass())) { Host.log(1, "forge: the renderer of " + te.getClass().getName() + " failed: " + t); Host.logThrowable(t); }
            }
        }
    }
}

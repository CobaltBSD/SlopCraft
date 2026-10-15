/* GuiOps - what a mod's GUI draws, recorded for the engine to draw.
 *
 * A Forge GuiContainer draws itself with vanilla's GUI calls - TextureManager.bindTexture, Gui.drawTexturedModalRect,
 * FontRenderer.drawString, GlStateManager.color - and the engine owns the GL context, so those calls are bridged to
 * append to this list, and src/forge/forge_bridge.c replays it with the engine's own GUI drawing (gui.h) in the same
 * frame. Everything a vanilla-style container screen draws is one of these ops; a screen that renders a 3D model
 * or its own vertex buffers draws nothing for that part.
 *
 * Recording is on while Guis runs a draw (begin / end), on the client thread. Outside every pass of the engine's, what
 * a mod draws on the client thread is collected too (r4), as GL would draw it into the back buffer: Minecraft.
 * updateDisplay presents it (a LoadingScreenRenderer's frame - vanilla's, or a mod's own - drawn while the mod does
 * long work of its own), and the engine's next pass throws it away, as its next frame draws over the back buffer. */
package slopcraft.forge;

import java.util.ArrayList;
import java.util.List;

public final class GuiOps {
    private GuiOps() {}

    public static final int BIND = 1, COLOR = 2, BLIT = 3, RECT = 4, GRADIENT = 5, TEXT = 6, ITEM = 7,
                            PUSH = 8, POP = 9, TRANSLATE = 10, SCALE = 11, BLEND = 12, VERTICES = 13, ROTATE = 14, TEXTURE = 15,
                            ITEM_MODEL = 16, MULT = 17, MATRIX_MODE = 18, LOAD_IDENTITY = 19, RESET_VIEW = 20,
                            CAPABILITY = 21, DEPTH_FUNC = 22, DEPTH_MASK = 23, COLOR_MASK = 24, CLEAR = 25, ALPHA_FUNC = 26,
                            BLEND_FUNC = 27, BLEND_FUNC_SEPARATE = 28, CALL_GL_LIST = 29, STD_LIGHTING = 30,
                            ACTIVE_TEXTURE = 31, LIGHTMAP = 32, MULTI_TEX_COORD = 33, FOG = 34, FOGI = 35, FOGF = 36, FOGV = 37;

    private static boolean on;
    private static int[] ops = new int[1024];
    private static int n;
    private static final List<String> strings = new ArrayList<>();

    static void begin() {
        on = true; n = 0; strings.clear();
        clientThread = Thread.currentThread();
        slopcraft.forge.client.Draw.activeTexture(33984); slopcraft.forge.client.GLTextures.resetBound();
    }

    /* r4 ---- the loose recording: what is drawn on the client thread outside the engine's passes */
    private static volatile Thread clientThread;
    private static boolean loose() {
        return !on && clientThread == Thread.currentThread() && !slopcraft.forge.client.Draw.recording();
    }

    /** Minecraft.updateDisplay: what was drawn since the last pass or present, on screen now (the engine replays it
     *  over the window and swaps, as Display.update does) */
    public static void sc_present() {
        if (on || clientThread != Thread.currentThread()) return;
        int[] out = new int[n];
        System.arraycopy(ops, 0, out, 0, n);
        Object[] r = {out, strings.toArray(new String[0])};
        n = 0;
        strings.clear();
        Engine.present(r);
    }

    /** the HUD pass (slopcraft.forge.client.Draw) records GUI drawing too */
    public static void sc_begin() { begin(); }
    public static Object[] sc_end() { return end(); }

    /** the recording: {int[] ops, String[] strings} */
    static Object[] end() {
        on = false;
        int[] out = new int[n];
        System.arraycopy(ops, 0, out, 0, n);
        Object[] r = new Object[] {out, strings.toArray(new String[0])};
        n = 0;                                    // the loose recording starts from nothing
        strings.clear();
        return r;
    }

    private static void put(int... v) {
        if (!on && !loose()) return;
        if (!on && n + v.length > (1 << 22)) { n = 0; strings.clear(); }   // a loose recording nobody presents
        if (n + v.length > ops.length) {
            int[] b = new int[Math.max(ops.length * 2, n + v.length)];
            System.arraycopy(ops, 0, b, 0, n);
            ops = b;
        }
        System.arraycopy(v, 0, ops, n, v.length);
        n += v.length;
    }

    private static int str(String s) {
        strings.add(s == null ? "" : s);
        return strings.size() - 1;
    }

    /** recording a screen's or the HUD's drawing - but not while a display list is being compiled, which records
     *  what is drawn into the list as GL compiles it (slopcraft.forge.client.Draw: a model's boxes the first time a
     *  screen draws them), to be drawn wherever the list is called */
    public static boolean recording() { return (on || loose()) && !slopcraft.forge.client.Draw.compilingList(); }

    /** what is recorded so far, taken out to be drawn now ({ops, strings}, or null for nothing): a mod's own GL
     *  call comes next (slopcraft.forge.client.GLBridge.flush), and the recording goes on after it */
    public static Object[] sc_takeChunk() {
        if (!on || n == 0) return null;
        int[] out = new int[n];
        System.arraycopy(ops, 0, out, 0, n);
        Object[] r = new Object[] {out, strings.toArray(new String[0])};
        n = 0;
        strings.clear();
        return r;
    }

    /** a texture bound on the unit the drawing has active (r4: the units past 0 as well, which the replay makes active
     *  as the drawing did - ACTIVE_TEXTURE) */
    public static void bind(String location) { if (on || loose()) put(BIND, str(location)); }
    public static void color(float r, float g, float b, float a) {
        if (on || loose()) put(COLOR, Float.floatToIntBits(r), Float.floatToIntBits(g), Float.floatToIntBits(b), Float.floatToIntBits(a));
    }
    /** drawScaledCustomSizeModalRect: (x, y) on screen, (u, v) and (uw, vh) in texels, (w, h) on screen */
    public static void blit(int x, int y, float u, float v, int uw, int vh, int w, int h, float texW, float texH) {
        if (on || loose()) put(BLIT, x, y, Float.floatToIntBits(u), Float.floatToIntBits(v), uw, vh, w, h,
                    Float.floatToIntBits(texW), Float.floatToIntBits(texH));
    }
    public static void rect(int x0, int y0, int x1, int y1, int argb) { if (on || loose()) put(RECT, x0, y0, x1, y1, argb); }
    public static void gradient(int x0, int y0, int x1, int y1, int top, int bottom) { if (on || loose()) put(GRADIENT, x0, y0, x1, y1, top, bottom); }
    public static void text(String s, float x, float y, int color, boolean shadow) {
        if (on || loose()) put(TEXT, str(s), Float.floatToIntBits(x), Float.floatToIntBits(y), color, shadow ? 1 : 0);
    }
    /** an item stack's icon (and, with overlay, its count and damage bar), by the engine's item id */
    public static void item(int engineItem, int count, int damage, int x, int y, boolean overlay, String countText) {
        if (on || loose()) put(ITEM, engineItem, count, damage, x, y, overlay ? 1 : 0, str(countText));
    }
    /** RenderItem.renderItem(stack, model) under the matrix a mod set up for the model's unit cube (JEI's item
     *  list): the engine's icon of the item, 16 pixels square, where that cube's centre is on the screen */
    public static void itemModel(int engineItem, int count, int damage) { if (on || loose()) put(ITEM_MODEL, engineItem, count, damage); }
    /** GlStateManager.multMatrix on a screen: the 16 floats, column by column */
    public static void mult(float[] m) {
        if ((!on && !loose()) || m == null || m.length < 16) return;
        int[] v = new int[17];
        v[0] = MULT;
        for (int i = 0; i < 16; i++) v[1 + i] = Float.floatToIntBits(m[i]);
        put(v);
    }
    /** GlStateManager.matrixMode / loadIdentity / ortho: a drawing in a projection of its own (a minimap in the
     *  window's pixels); the engine's HUD projection and matrix are back when the drawing is over */
    public static void matrixMode(int mode) { if (on || loose()) put(MATRIX_MODE, mode); }
    public static void loadIdentity() { if (on || loose()) put(LOAD_IDENTITY); }
    /** EntityRenderer.setupOverlayRendering: the HUD's projection and matrix as the engine set them up */
    public static void resetView() { if (on || loose()) put(RESET_VIEW); }

    /** GlStateManager's depth test, alpha test, culling (the GL capability), depth function and mask, colour mask,
     *  depth/stencil clear, alpha function and blend factors; the engine's own state is back when the drawing ends */
    public static void capability(int cap, boolean enable) { if (on || loose()) put(CAPABILITY, cap, enable ? 1 : 0); }
    public static void depthFunc(int func) { if (on || loose()) put(DEPTH_FUNC, func); }
    public static void depthMask(boolean flag) { if (on || loose()) put(DEPTH_MASK, flag ? 1 : 0); }
    public static void colorMask(boolean r, boolean g, boolean b, boolean a) { if (on || loose()) put(COLOR_MASK, (r ? 1 : 0) | (g ? 2 : 0) | (b ? 4 : 0) | (a ? 8 : 0)); }
    public static void clear(int mask) { if (on || loose()) put(CLEAR, mask); }
    public static void alphaFunc(int func, float ref) { if (on || loose()) put(ALPHA_FUNC, func, Float.floatToRawIntBits(ref)); }
    public static void blendFunc(int src, int dst) { if (on || loose()) put(BLEND_FUNC, src, dst); }
    public static void blendFuncSeparate(int src, int dst, int srcA, int dstA) { if (on || loose()) put(BLEND_FUNC_SEPARATE, src, dst, srcA, dstA); }
    /** a GL display list of a mod's own GL calls (slopcraft.forge.client.Draw: compiled with one of the layer's lists) */
    public static void callGlList(int id) { if (on || loose()) put(CALL_GL_LIST, id); }
    /** RenderHelper's lights: 0 off, 1 the standard item lighting, 2 the GUI's (a model a screen draws) */
    public static void stdLighting(int kind) { if (on || loose()) put(STD_LIGHTING, kind); }

    public static void push() { if (on || loose()) put(PUSH); }
    public static void pop() { if (on || loose()) put(POP); }
    public static void translate(float x, float y, float z) {
        if (on || loose()) put(TRANSLATE, Float.floatToIntBits(x), Float.floatToIntBits(y), Float.floatToIntBits(z));
    }
    public static void scale(float x, float y, float z) {
        if (on || loose()) put(SCALE, Float.floatToIntBits(x), Float.floatToIntBits(y), Float.floatToIntBits(z));
    }
    public static void blend(boolean enable) { if (on || loose()) put(BLEND, enable ? 1 : 0); }
    /** GlStateManager.enable/disableTexture2D: whether a Tessellator batch samples the bound texture */
    public static void texture(boolean enable) {
        if (!on && !loose()) return;
        if (slopcraft.forge.client.Draw.unit0()) put(TEXTURE, enable ? 1 : 0);
        else put(CAPABILITY, 3553, enable ? 1 : 0);          // r4: GL_TEXTURE_2D on the unit past 0 the drawing has active
    }

    /* r4 ---- the texture unit (GL13.glActiveTexture, OpenGlHelper.setActiveTexture), the light map
     * (EntityRenderer.enableLightmap / disableLightmap: the engine's on unit 1) and a unit's coordinates
     * (OpenGlHelper.setLightmapTextureCoords), and the fog (GlStateManager.enableFog, setFog*, glFog*) - on a screen
     * or over the HUD as in the world's drawing; the engine's own state is back when the drawing ends */
    public static void activeTexture(int unit) { if (on || loose()) put(ACTIVE_TEXTURE, unit); }
    public static void lightmap(boolean enable) { if (on || loose()) put(LIGHTMAP, enable ? 1 : 0); }
    public static void multiTexCoord(int unit, float s, float t) { if (on || loose()) put(MULTI_TEX_COORD, unit, Float.floatToIntBits(s), Float.floatToIntBits(t)); }
    public static void fog(int mode, float start, float end, float density) {
        if (on || loose()) put(FOG, mode, Float.floatToIntBits(start), Float.floatToIntBits(end), Float.floatToIntBits(density));
    }
    public static void fogi(int pname, int param) { if (on || loose()) put(FOGI, pname, param); }
    public static void fogf(int pname, float param) { if (on || loose()) put(FOGF, pname, Float.floatToIntBits(param)); }
    public static void fogv(int pname, float a, float b, float c, float d) {
        if (on || loose()) put(FOGV, pname, Float.floatToIntBits(a), Float.floatToIntBits(b), Float.floatToIntBits(c), Float.floatToIntBits(d));
    }
    public static void rotate(float angle, float x, float y, float z) {
        if (on || loose()) put(ROTATE, Float.floatToIntBits(angle), Float.floatToIntBits(x), Float.floatToIntBits(y), Float.floatToIntBits(z));
    }
    /** a Tessellator batch on a screen: mode (GL, 0..7), layout (Draw.VF_*), vertex count, then the floats' bits */
    public static void vertices(int mode, int fmt, int count, float[] data, int floats) {
        if ((!on && !loose()) || count <= 0) return;
        int[] v = new int[4 + floats];
        v[0] = VERTICES; v[1] = mode; v[2] = fmt; v[3] = count;
        for (int i = 0; i < floats; i++) v[4 + i] = Float.floatToIntBits(data[i]);
        put(v);
    }
}

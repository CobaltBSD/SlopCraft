/* GuiOps - what a mod's GUI draws, recorded for the engine to draw.
 *
 * A Forge GuiContainer draws itself with vanilla's GUI calls - TextureManager.bindTexture, Gui.drawTexturedModalRect,
 * FontRenderer.drawString, GlStateManager.color - and the engine owns the GL context, so those calls are bridged to
 * append to this list, and src/forge/forge_bridge.c replays it with the engine's own GUI drawing (gui.h) in the same
 * frame. Everything a vanilla-style container screen draws is one of these ops; a screen that renders a 3D model
 * or its own vertex buffers draws nothing for that part.
 *
 * Recording is only on while Guis runs a draw (begin / end), on the client thread; outside that the bridged calls
 * do nothing, which is also what they do when a mod calls them at some other time. */
package slopcraft.forge;

import java.util.ArrayList;
import java.util.List;

public final class GuiOps {
    private GuiOps() {}

    public static final int BIND = 1, COLOR = 2, BLIT = 3, RECT = 4, GRADIENT = 5, TEXT = 6, ITEM = 7,
                            PUSH = 8, POP = 9, TRANSLATE = 10, SCALE = 11, BLEND = 12, VERTICES = 13, ROTATE = 14, TEXTURE = 15,
                            ITEM_MODEL = 16, MULT = 17, MATRIX_MODE = 18, LOAD_IDENTITY = 19, RESET_VIEW = 20,
                            CAPABILITY = 21, DEPTH_FUNC = 22, DEPTH_MASK = 23, COLOR_MASK = 24, CLEAR = 25, ALPHA_FUNC = 26,
                            BLEND_FUNC = 27;

    private static boolean on;
    private static int[] ops = new int[1024];
    private static int n;
    private static final List<String> strings = new ArrayList<>();

    static void begin() { on = true; n = 0; strings.clear(); slopcraft.forge.client.Draw.activeTexture(33984); }

    /** the HUD pass (slopcraft.forge.client.Draw) records GUI drawing too */
    public static void sc_begin() { begin(); }
    public static Object[] sc_end() { return end(); }

    /** the recording: {int[] ops, String[] strings} */
    static Object[] end() {
        on = false;
        int[] out = new int[n];
        System.arraycopy(ops, 0, out, 0, n);
        return new Object[] {out, strings.toArray(new String[0])};
    }

    private static void put(int... v) {
        if (!on) return;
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

    public static boolean recording() { return on; }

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

    public static void bind(String location) { if (on && slopcraft.forge.client.Draw.unit0()) put(BIND, str(location)); }
    public static void color(float r, float g, float b, float a) {
        if (on) put(COLOR, Float.floatToIntBits(r), Float.floatToIntBits(g), Float.floatToIntBits(b), Float.floatToIntBits(a));
    }
    /** drawScaledCustomSizeModalRect: (x, y) on screen, (u, v) and (uw, vh) in texels, (w, h) on screen */
    public static void blit(int x, int y, float u, float v, int uw, int vh, int w, int h, float texW, float texH) {
        if (on) put(BLIT, x, y, Float.floatToIntBits(u), Float.floatToIntBits(v), uw, vh, w, h,
                    Float.floatToIntBits(texW), Float.floatToIntBits(texH));
    }
    public static void rect(int x0, int y0, int x1, int y1, int argb) { if (on) put(RECT, x0, y0, x1, y1, argb); }
    public static void gradient(int x0, int y0, int x1, int y1, int top, int bottom) { if (on) put(GRADIENT, x0, y0, x1, y1, top, bottom); }
    public static void text(String s, float x, float y, int color, boolean shadow) {
        if (on) put(TEXT, str(s), Float.floatToIntBits(x), Float.floatToIntBits(y), color, shadow ? 1 : 0);
    }
    /** an item stack's icon (and, with overlay, its count and damage bar), by the engine's item id */
    public static void item(int engineItem, int count, int damage, int x, int y, boolean overlay, String countText) {
        if (on) put(ITEM, engineItem, count, damage, x, y, overlay ? 1 : 0, str(countText));
    }
    /** RenderItem.renderItem(stack, model) under the matrix a mod set up for the model's unit cube (JEI's item
     *  list): the engine's icon of the item, 16 pixels square, where that cube's centre is on the screen */
    public static void itemModel(int engineItem, int count, int damage) { if (on) put(ITEM_MODEL, engineItem, count, damage); }
    /** GlStateManager.multMatrix on a screen: the 16 floats, column by column */
    public static void mult(float[] m) {
        if (!on || m == null || m.length < 16) return;
        int[] v = new int[17];
        v[0] = MULT;
        for (int i = 0; i < 16; i++) v[1 + i] = Float.floatToIntBits(m[i]);
        put(v);
    }
    /** GlStateManager.matrixMode / loadIdentity / ortho: a drawing in a projection of its own (a minimap in the
     *  window's pixels); the engine's HUD projection and matrix are back when the drawing is over */
    public static void matrixMode(int mode) { if (on) put(MATRIX_MODE, mode); }
    public static void loadIdentity() { if (on) put(LOAD_IDENTITY); }
    /** EntityRenderer.setupOverlayRendering: the HUD's projection and matrix as the engine set them up */
    public static void resetView() { if (on) put(RESET_VIEW); }

    /** GlStateManager's depth test, alpha test, culling (the GL capability), depth function and mask, colour mask,
     *  depth/stencil clear, alpha function and blend factors; the engine's own state is back when the drawing ends */
    public static void capability(int cap, boolean enable) { if (on) put(CAPABILITY, cap, enable ? 1 : 0); }
    public static void depthFunc(int func) { if (on) put(DEPTH_FUNC, func); }
    public static void depthMask(boolean flag) { if (on) put(DEPTH_MASK, flag ? 1 : 0); }
    public static void colorMask(boolean r, boolean g, boolean b, boolean a) { if (on) put(COLOR_MASK, (r ? 1 : 0) | (g ? 2 : 0) | (b ? 4 : 0) | (a ? 8 : 0)); }
    public static void clear(int mask) { if (on) put(CLEAR, mask); }
    public static void alphaFunc(int func, float ref) { if (on) put(ALPHA_FUNC, func, Float.floatToRawIntBits(ref)); }
    public static void blendFunc(int src, int dst) { if (on) put(BLEND_FUNC, src, dst); }

    public static void push() { if (on) put(PUSH); }
    public static void pop() { if (on) put(POP); }
    public static void translate(float x, float y, float z) {
        if (on) put(TRANSLATE, Float.floatToIntBits(x), Float.floatToIntBits(y), Float.floatToIntBits(z));
    }
    public static void scale(float x, float y, float z) {
        if (on) put(SCALE, Float.floatToIntBits(x), Float.floatToIntBits(y), Float.floatToIntBits(z));
    }
    public static void blend(boolean enable) { if (on) put(BLEND, enable ? 1 : 0); }
    /** GlStateManager.enable/disableTexture2D: whether a Tessellator batch samples the bound texture */
    public static void texture(boolean enable) { if (on && slopcraft.forge.client.Draw.unit0()) put(TEXTURE, enable ? 1 : 0); }
    public static void rotate(float angle, float x, float y, float z) {
        if (on) put(ROTATE, Float.floatToIntBits(angle), Float.floatToIntBits(x), Float.floatToIntBits(y), Float.floatToIntBits(z));
    }
    /** a Tessellator batch on a screen: mode (GL, 0..7), layout (Draw.VF_*), vertex count, then the floats' bits */
    public static void vertices(int mode, int fmt, int count, float[] data, int floats) {
        if (!on || count <= 0) return;
        int[] v = new int[4 + floats];
        v[0] = VERTICES; v[1] = mode; v[2] = fmt; v[3] = count;
        for (int i = 0; i < floats; i++) v[4 + i] = Float.floatToIntBits(data[i]);
        put(v);
    }
}

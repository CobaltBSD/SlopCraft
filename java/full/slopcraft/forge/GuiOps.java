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
                            PUSH = 8, POP = 9, TRANSLATE = 10, SCALE = 11, BLEND = 12, VERTICES = 13, ROTATE = 14, TEXTURE = 15;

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

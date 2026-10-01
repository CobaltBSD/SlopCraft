/* GLBridge - a mod's own OpenGL calls, on the engine's GL context.
 *
 * The layer reports OpenGL 1.4 at most and no extension with entry points of its own (GLInfo,
 * org.lwjgl.opengl.ContextCapabilities): no buffers, framebuffers or shaders, so a mod takes the fixed-function,
 * immediate-mode path it has for such a card - a minimap's tiles, its frame, its markers. LWJGL 2's GL11 to GL14 are
 * LWJGL's own Java here, over natives the engine implements (src/forge/forge_gl_natives.inc, registered by
 * nRegister), whose function addresses this fills into the ContextCapabilities GLContext hands out (addresses):
 *
 *  - what is recorded with the drawing a mod does through vanilla's calls (GlStateManager, the Tessellator; GuiOps
 *    on a screen or the HUD, Draw in the world) is recorded for these calls too - the matrix stack, the state
 *    GlStateManager has calls for, immediate mode, display lists - and texture objects are the engine's textures
 *    of the mod's pixels (GLTextures): java/tools/gen_gl11.py's GL11Recorder ... GL14Recorder, which ShimGen makes
 *    the classes call;
 *  - every other call (the scissor and stencil tests, the colour mask, client arrays and glDrawArrays, glReadPixels,
 *    glPixelStore ...) reaches the driver as it would in Forge. ShimGen puts a call to sync() at the top of each of
 *    those methods: a GL call works only on the thread that owns the context (the game's own) once the context is
 *    there - on any other thread, or with no context (the headless build), the method does nothing and returns
 *    zero - and what the mod recorded before it is replayed first (flush), so that its own GL and its recorded
 *    drawing reach the context in the order it made them;
 *  - the first such call saves the engine's GL state (nRawBegin), which the engine restores when the pass or event
 *    that called the mod is over (forge_ext.c forge_gl_settle). */
package slopcraft.forge.client;

import slopcraft.forge.GuiOps;
import slopcraft.forge.Host;

public final class GLBridge {
    private GLBridge() {}

    /** set by forge_ext.c when the natives are registered */
    static boolean wired;

    static native boolean nAvailable();
    static native boolean nRegister();
    static native long nAddress(String function);
    static native void nRawBegin();
    static native void nGuiChunk(Object[] recording);
    static native void nWorldChunk(Object[] recording);
    static native void nCapability(int cap, boolean on);
    static native void nSettle();

    /** the classes whose natives the engine implements: the core versions the layer reports */
    private static final String[] CORE = {"org.lwjgl.opengl.GL11", "org.lwjgl.opengl.GL12", "org.lwjgl.opengl.GL13", "org.lwjgl.opengl.GL14"};

    /** the engine's GL state back as it was before the mods' own GL calls since the last time (Host, after the
     *  mods' loading stages, which are not a pass or an event the engine settles after itself) */
    public static void settle() { if (wired && ready()) nSettle(); }

    private static volatile Thread glThread;
    private static boolean failed;
    /** ContextCapabilities' address fields of GL11 - GL14's functions, and each one's entry point */
    private static java.lang.reflect.Field[] fields;
    private static long[] entry;

    /** the natives registered and the entry points found, on the game's thread; false when the mods get no GL */
    public static synchronized boolean init() {
        if (glThread != null) return Thread.currentThread() == glThread;
        if (failed || !wired) return false;
        try {
            if (!nAvailable()) return false;            // not the game's thread yet, or headless: asked again later
            if (!nRegister()) { failed = true; return false; }
            java.util.List<java.lang.reflect.Field> fs = new java.util.ArrayList<>();
            java.util.List<Long> es = new java.util.ArrayList<>();
            int missing = 0;
            for (String cn : CORE) {
                for (java.lang.reflect.Method m : Class.forName(cn).getDeclaredMethods()) {
                    if (!java.lang.reflect.Modifier.isNative(m.getModifiers()) || !m.getName().startsWith("ngl")) continue;
                    String fn = m.getName().substring(1);
                    java.lang.reflect.Field f;
                    try { f = org.lwjgl.opengl.ContextCapabilities.class.getDeclaredField(fn); }
                    catch (NoSuchFieldException e) { continue; }
                    if (f.getType() != long.class) continue;
                    long a = nAddress(fn);
                    if (a == 0) { missing++; continue; }
                    f.setAccessible(true);
                    fs.add(f);
                    es.add(a);
                }
            }
            fields = fs.toArray(new java.lang.reflect.Field[0]);
            entry = new long[es.size()];
            for (int i = 0; i < entry.length; i++) entry[i] = es.get(i);
            glThread = Thread.currentThread();
            addresses(org.lwjgl.opengl.GLContext.getCapabilities());
            Host.log(0, "forge: OpenGL for the mods: GL11 - GL14, " + entry.length + " functions" + (missing > 0 ? " (" + missing + " not in the driver)" : ""));
            return true;
        } catch (Throwable t) {
            failed = true;
            Host.log(1, "forge: the mods get no OpenGL of their own: " + t);
            return false;
        }
    }

    /** GLContext.getCapabilities: GL11 - GL14's entry points into a ContextCapabilities (none until init) */
    public static void addresses(org.lwjgl.opengl.ContextCapabilities caps) {
        java.lang.reflect.Field[] fs = fields;
        long[] es = entry;
        if (caps == null || fs == null) return;
        for (int i = 0; i < fs.length; i++) {
            try { fs[i].setLong(caps, es[i]); } catch (IllegalAccessException e) { /* not settable: left 0 */ }
        }
    }

    /** a GL call is about to be made (the guard ShimGen puts at the top of every GL11 - GL14 method it does not
     *  record) */
    public static boolean sync() {
        Thread t = Thread.currentThread();
        if (t != glThread && (glThread != null || !init())) return false;
        flush();
        nRawBegin();
        return true;
    }

    /** what is recorded so far, drawn now (GuiOps on a screen or the HUD, Draw in the world) */
    public static void flush() {
        try {
            Object[] g = GuiOps.sc_takeChunk();
            if (g != null) nGuiChunk(g);
            Object[] w = Draw.sc_takeChunk();
            if (w != null) nWorldChunk(w);
        } catch (Throwable t) {
            Host.log(1, "forge: drawing what a mod recorded before its own GL: " + t);
        }
    }

    /** GL11.glEnable / glDisable of a capability GlStateManager has no call for (the scissor test, the stencil
     *  test): the real call, in its place among the recorded ones */
    public static void capability(int cap, boolean on) {
        if (!sync()) return;
        nCapability(cap, on);
    }

    /** whether a mod's GL calls work (on the GL thread, with the natives registered) */
    public static boolean ready() { return glThread != null && Thread.currentThread() == glThread; }
}

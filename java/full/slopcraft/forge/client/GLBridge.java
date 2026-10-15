/* GLBridge - a mod's own OpenGL calls, on the engine's GL context.
 *
 * Every GL class of LWJGL 2's - GL11 to GL45 and every extension's - is LWJGL's own Java here, over natives the engine
 * implements (src/forge/forge_gl_natives.inc, registered by nRegister), and LWJGL's own ContextCapabilities looks up
 * their entry points on the engine's context (org.lwjgl.opengl.GLContext: address), as it does on a context of its
 * own: what the driver has is reported and called, what it has not is reported missing and throws "Function is not
 * supported" as on a card without it - framebuffers, buffer objects, GLSL, queries, whatever the driver offers.
 *
 *  - what is recorded with the drawing a mod does through vanilla's calls (GlStateManager, the Tessellator; GuiOps
 *    on a screen or the HUD, Draw in the world) is recorded for these calls too - the matrix stack, the state
 *    GlStateManager has calls for, immediate mode, display lists - and texture objects are the engine's textures
 *    of the mod's pixels (GLTextures): java/tools/gen_gl11.py's GL11Recorder ... GL14Recorder, which ShimGen makes
 *    the classes call;
 *  - every other call (framebuffers, buffer objects, shaders and their uniforms, the scissor and stencil tests,
 *    client arrays and glDrawArrays, glReadPixels, a texture's parameters...) reaches the driver as it would in
 *    Forge. ShimGen puts a call to sync() at the top of each of those methods: a GL call works only on the thread
 *    that owns the context (the game's own) once the context is there - on any other thread, or with no context
 *    (the headless build), the method does nothing and returns zero - and what the mod recorded before it is
 *    replayed first (flush), so that its own GL and its recorded drawing reach the context in the order it made
 *    them: a framebuffer a mod binds, draws into with vanilla's calls and unbinds holds that drawing. The texture a
 *    call works on is the one the mod bound last on the unit it made active (sync binds it: the texture names of the
 *    layer are the engine's), so a texture's parameters, its mipmaps and a copy into it land where they do in Forge;
 *  - the first such call saves the engine's GL state (nRawBegin), which the engine restores when the pass or event
 *    that called the mod is over (forge_ext.c forge_gl_settle): the attributes, the client arrays, the matrices, and
 *    the bindings the attribute stack does not keep - the framebuffer, the program, the vertex array and the
 *    buffers. */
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
    static native void nClear(int mask);
    static native void nSettle();
    /** the texture named name (a resource, "*blocks", a mod's own texture) bound on texture unit unit (0, 1, ...) */
    static native void nTexture(int unit, String name);
    /** the GL texture a texture name stands for, made (empty) when the engine has none of it yet */
    static native int nTextureName(String name);
    /** the framebuffer the engine draws into (0, the window's, but for the terminal build's own) */
    static native int nEngineFramebuffer();
    /** a GL display list begun (glGenLists, glNewList GL_COMPILE), ended, deleted: a mod's own GL calls as it
     *  compiles one of the layer's display lists (Draw.newList) */
    static native int nListBegin();
    static native void nListEnd();
    static native void nListDelete(int id);

    /** the engine's GL state back as it was before the mods' own GL calls since the last time (Host, after the
     *  mods' loading stages, which are not a pass or an event the engine settles after itself) */
    public static void settle() { if (wired && ready()) nSettle(); }

    private static volatile Thread glThread;
    private static boolean failed;

    /** the natives registered, on the game's thread once its context exists; false when the mods get no GL (yet) */
    public static synchronized boolean init() {
        if (glThread != null) return Thread.currentThread() == glThread;
        if (failed || !wired) return false;
        try {
            if (!nAvailable() || !GLInfo.ready()) return false;    // not the game's thread or no context yet, or headless
            if (!nRegister()) { failed = true; return false; }
            glThread = Thread.currentThread();
            return true;
        } catch (Throwable t) {
            failed = true;
            Host.log(1, "forge: the mods get no OpenGL of their own: " + t);
            return false;
        }
    }

    /** GLContext.getFunctionAddress: a GL function's entry point on the engine's context (0: none, or not the game's
     *  thread) */
    public static long address(String function) {
        if (function == null || !ready()) return 0L;
        try { return nAddress(function); } catch (Throwable t) { return 0L; }
    }

    /** GLContext made LWJGL's capabilities of the engine's context */
    public static void made(org.lwjgl.opengl.ContextCapabilities caps) {
        int found = 0, all = 0;
        for (java.lang.reflect.Field f : org.lwjgl.opengl.ContextCapabilities.class.getDeclaredFields()) {
            if (f.getType() != long.class || java.lang.reflect.Modifier.isStatic(f.getModifiers())) continue;
            all++;
            try { f.setAccessible(true); if (f.getLong(caps) != 0L) found++; } catch (Throwable t) { /* not counted */ }
        }
        Host.log(0, "forge: OpenGL for the mods: " + GLInfo.string(7938) + " (" + GLInfo.string(7937) + "), " + found + " of "
                    + all + " LWJGL functions in the driver; framebuffers " + (caps.OpenGL30 || caps.GL_ARB_framebuffer_object
                    || caps.GL_EXT_framebuffer_object ? "yes" : "no") + ", GLSL " + (caps.OpenGL20 ? "yes" : "no"));
    }

    /** a ContextCapabilities that LWJGL's constructor did not make: nothing supported (before the engine's context
     *  exists), or - full - the context's versions and extensions with the entry points that could be found, where
     *  LWJGL would not make one at all for want of a GL 1.1 entry point (the software rasteriser) */
    public static org.lwjgl.opengl.ContextCapabilities bareCapabilities(boolean full) {
        try {
            Class<?> uc = Class.forName("sun.misc.Unsafe");
            java.lang.reflect.Field tf = uc.getDeclaredField("theUnsafe");
            tf.setAccessible(true);
            Object unsafe = tf.get(null);
            Class<org.lwjgl.opengl.ContextCapabilities> k = org.lwjgl.opengl.ContextCapabilities.class;
            org.lwjgl.opengl.ContextCapabilities c = k.cast(uc.getMethod("allocateInstance", Class.class).invoke(unsafe, k));
            set(c, "util", "org.lwjgl.opengl.APIUtil");
            set(c, "tracker", "org.lwjgl.opengl.StateTracker");
            if (full) {
                java.util.Set<String> ext = new java.util.HashSet<>();
                java.lang.reflect.Method se = Class.forName("org.lwjgl.opengl.GLContext").getDeclaredMethod("getSupportedExtensions", java.util.Set.class);
                se.setAccessible(true);
                se.invoke(null, ext);
                for (java.lang.reflect.Field f : k.getDeclaredFields()) {
                    if (java.lang.reflect.Modifier.isStatic(f.getModifiers())) continue;
                    f.setAccessible(true);
                    if (f.getType() == boolean.class && ext.contains(f.getName())) f.setBoolean(c, true);
                    else if (f.getType() == long.class && f.getName().startsWith("gl")) f.setLong(c, address(f.getName()));
                }
            }
            return c;
        } catch (Throwable t) {
            Host.log(1, "forge: capabilities without a context: " + t);
            return null;
        }
    }

    private static void set(Object c, String field, String cls) throws Exception {
        java.lang.reflect.Constructor<?> k = Class.forName(cls).getDeclaredConstructor();
        k.setAccessible(true);
        java.lang.reflect.Field f = org.lwjgl.opengl.ContextCapabilities.class.getDeclaredField(field);
        f.setAccessible(true);
        f.set(c, k.newInstance());
    }

    /** a GL call is about to be made (the guard ShimGen puts at the top of every GL method it does not record):
     *  what was recorded before it drawn, the engine's state saved, and the texture the mod has bound on the unit it
     *  made active bound in the driver */
    public static boolean sync() {
        Thread t = Thread.currentThread();
        if (t != glThread && (glThread != null || !init())) return false;
        flush();
        nRawBegin();
        // compiling a display list: the call goes into a GL list of its own until it returns (after())
        if (!rawOpen && Draw.compilingList()) rawOpen = Draw.rawListOpen() != 0;
        int unit = Draw.activeUnitIndex();
        String name = GLTextures.boundName(unit);
        if (name != null) nTexture(unit, name);
        return true;
    }

    private static boolean rawOpen;

    /** a GL call is over (the call ShimGen puts before each of a GL method's returns): the GL list a compilation's
     *  call went into ended - and before anything else the layer records or the engine does in GL (Draw.op,
     *  Draw.endList), should the call have thrown */
    public static void after() {
        if (rawOpen) {
            rawOpen = false;
            nListEnd();
        }
    }

    static int listBegin() { try { return nListBegin(); } catch (Throwable t) { return 0; } }
    static void deleteList(int id) { if (id > 0 && ready()) { try { nListDelete(id); } catch (Throwable t) { /* gone with the context */ } } }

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

    /** glClear outside a drawing pass (a framebuffer a mod clears as it makes it): the real call */
    public static void clear(int mask) {
        if (!sync()) return;
        nClear(mask);
    }

    /** the GL texture of a texture name (0 when there is no context on this thread) */
    static int textureName(String name) {
        if (name == null || !ready()) return 0;
        try { return nTextureName(name); } catch (Throwable t) { return 0; }
    }

    /** the framebuffer object the engine draws into: Minecraft.getFramebuffer's */
    public static int engineFramebuffer() {
        if (!ready()) return 0;
        try { return nEngineFramebuffer(); } catch (Throwable t) { return 0; }
    }

    /** glBindFramebuffer's framebuffer: 0, the window's, is the framebuffer the engine draws the frame into (the same
     *  but for the terminal build, whose frame is a framebuffer object of its own) */
    public static int framebufferName(int framebuffer) { return framebuffer == 0 ? engineFramebuffer() : framebuffer; }

    /** whether a mod's GL calls work (on the GL thread, with the natives registered) */
    public static boolean ready() { return glThread != null && Thread.currentThread() == glThread; }
}

/* org.lwjgl.opengl.GLContext, the Forge layer's stand-in: there is no GL context in the JVM (the engine draws, a mod's GL
 * is recorded - slopcraft.forge.client.Draw), so the real class throws "No OpenGL context found in the current thread".
 * Here the capabilities are the engine's context's, as far as the recording carries them
 * (slopcraft.forge.client.GLInfo, ContextCapabilities), the same on every thread; making a context current and
 * loading the GL library do nothing. The function addresses are those of GL11 to GL14 on the engine's context, once
 * the game's thread has made its first GL call (slopcraft.forge.client.GLBridge); every other one is 0. */
package org.lwjgl.opengl;

public final class GLContext {
    private static ContextCapabilities caps;

    public GLContext() {}

    public static synchronized ContextCapabilities getCapabilities() {
        if (caps != null) return caps;
        ContextCapabilities c = new ContextCapabilities();
        slopcraft.forge.client.GLBridge.addresses(c);
        if (slopcraft.forge.client.GLInfo.ready()) caps = c;     // kept once the engine's context has answered
        return c;
    }

    static ContextCapabilities getCapabilities(Object context) { return getCapabilities(); }
    static void setCapabilities(ContextCapabilities capabilities) {}
    static long getPlatformSpecificFunctionAddress(String function_prefix, String[] os_prefixes, String[] os_function_prefixes, String function) { return 0L; }
    static long getFunctionAddress(String[] aliases) { return 0L; }
    static long getFunctionAddress(String name) { return 0L; }

    /** the extensions reported, into the set; the version as LWJGL counts it (major * 10 + minor) */
    static int getSupportedExtensions(java.util.Set<String> supported) {
        String ext = slopcraft.forge.client.GLInfo.string(7939);
        if (ext != null) for (String e : ext.split(" ")) if (!e.isEmpty()) supported.add(e);
        for (int v = 14; v >= 11; v--) if (slopcraft.forge.client.GLInfo.version(v)) return v;
        return 11;
    }

    static void initNativeStubs(Class<?> extension_class, java.util.Set supported_extensions, String ext_name) {}
    public static synchronized void useContext(Object context) {}
    public static synchronized void useContext(Object context, boolean forwardCompatible) {}
    public static synchronized void loadOpenGLLibrary() {}
    public static synchronized void unloadOpenGLLibrary() {}
    static void resetNativeStubs(Class clazz) {}
}

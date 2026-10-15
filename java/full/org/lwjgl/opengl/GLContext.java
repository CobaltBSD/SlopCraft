/* org.lwjgl.opengl.GLContext, the Forge layer's stand-in: there is no GL context of LWJGL's in the JVM - the engine
 * has made its own, current on the game's thread - so the real class throws "No OpenGL context found in the current
 * thread". Here the capabilities are LWJGL's own ContextCapabilities, made as LWJGL makes them on a real context: its
 * every flag and function address worked out from the engine's context - getFunctionAddress is the engine's entry
 * point lookup (slopcraft.forge.client.GLBridge.address: the driver's, as the chunk renderer resolves its own), and
 * getSupportedExtensions the engine's context's version and extension string - so a mod sees the GL the driver has,
 * and an extension whose entry points the driver lacks is reported missing exactly as LWJGL reports it. They are made
 * once, on the game's thread, the first time they are asked for after its context exists, and are the same on every
 * thread after (LWJGL's are per context; there is one). Before that - a mod constructed before the engine's window,
 * or asking from another thread first - they report nothing at all, and are asked again next time. Making a context current and
 * loading the GL library do nothing: the engine has done both. */
package org.lwjgl.opengl;

public final class GLContext {
    private static volatile ContextCapabilities caps;
    private static ContextCapabilities none;
    /** the capabilities being made: LWJGL's constructor makes them current (setCapabilities) before its state
     *  tracker asks GL for its limits through them */
    private static ContextCapabilities building;

    public GLContext() {}

    public static ContextCapabilities getCapabilities() {
        ContextCapabilities c = caps;
        return c != null ? c : make();
    }

    private static synchronized ContextCapabilities make() {
        if (caps != null) return caps;
        if (building != null) return building;
        if (slopcraft.forge.client.GLBridge.init()) {
            ContextCapabilities c;
            try { c = new ContextCapabilities(false); }
            catch (Throwable t) {
                building = null;
                // LWJGL's "GL11 not supported": a context without every GL 1.1 entry point (the terminal build's
                // software rasteriser resolves none through its lookup); its GL 1.1 is still there, and what the
                // layer records works on it, so the mods get capabilities with what could be found
                slopcraft.forge.Host.log(1, "forge: LWJGL's capabilities of the engine's context: " + t);
                c = slopcraft.forge.client.GLBridge.bareCapabilities(true);
            }
            building = null;
            caps = c;
            slopcraft.forge.client.GLBridge.made(c);
            return c;
        }
        if (none == null) none = slopcraft.forge.client.GLBridge.bareCapabilities(false);
        return none;
    }

    static ContextCapabilities getCapabilities(Object context) { return getCapabilities(); }
    static synchronized void setCapabilities(ContextCapabilities capabilities) { if (caps == null) building = capabilities; }

    /** LWJGL's: the function under the platform's name for it (glXSwapIntervalSGI is wglSwapIntervalEXT on Windows) */
    static long getPlatformSpecificFunctionAddress(String function_prefix, String[] os_prefixes, String[] os_function_prefixes, String function) {
        String os = System.getProperty("os.name", "");
        for (int i = 0; i < os_prefixes.length; i++)
            if (os.startsWith(os_prefixes[i])) return getFunctionAddress(function.replaceFirst(function_prefix, os_function_prefixes[i]));
        return 0L;
    }

    /** LWJGL's: the first of the names the driver has */
    static long getFunctionAddress(String[] aliases) {
        for (String a : aliases) {
            long p = getFunctionAddress(a);
            if (p != 0L) return p;
        }
        return 0L;
    }

    /** the engine's context's entry point (0 for none, or off the game's thread) */
    static long getFunctionAddress(String name) { return slopcraft.forge.client.GLBridge.address(name); }

    /** LWJGL's: "OpenGL11" ... up to the context's version, and every extension the context names; the profile mask,
     *  which is the compatibility profile's from 3.2 on (the engine draws with the fixed-function pipeline) */
    static int getSupportedExtensions(java.util.Set<String> supported) {
        String version = slopcraft.forge.client.GLInfo.string(7938);
        int major = 1, minor = 1;
        java.util.regex.Matcher m = java.util.regex.Pattern.compile("^(\\d+)\\.(\\d+)").matcher(version == null ? "" : version.trim());
        if (m.find()) { major = Integer.parseInt(m.group(1)); minor = Integer.parseInt(m.group(2)); }
        final int[][] versions = {{1, 2, 3, 4, 5}, {0, 1}, {0, 1, 2, 3}, {0, 1, 2, 3, 4, 5}};
        for (int v = 1; v <= versions.length; v++)
            for (int n : versions[v - 1])
                if (v < major || (v == major && n <= minor)) supported.add("OpenGL" + v + n);
        String ext = slopcraft.forge.client.GLInfo.string(7939);
        if (ext != null) for (String e : ext.split(" ")) if (!e.isEmpty()) supported.add(e);
        return major > 3 || (major == 3 && minor >= 2) ? 2 : 0;      // GL_CONTEXT_COMPATIBILITY_PROFILE_BIT
    }

    static void initNativeStubs(Class<?> extension_class, java.util.Set supported_extensions, String ext_name) {}
    public static synchronized void useContext(Object context) {}
    public static synchronized void useContext(Object context, boolean forwardCompatible) {}
    public static synchronized void loadOpenGLLibrary() {}
    public static synchronized void unloadOpenGLLibrary() {}
    static void resetNativeStubs(Class clazz) {}
}

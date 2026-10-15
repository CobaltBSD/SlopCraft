/* GLInfo - the engine's OpenGL context as a mod is told of it: its GL_VENDOR, GL_RENDERER, GL_VERSION and
 * GL_EXTENSIONS, asked of the driver on the game's thread (Engine.glStrings) and kept for every thread after. LWJGL's
 * GLContext makes its capabilities of the version and the extensions (java/full/org/lwjgl/opengl/GLContext.java), and
 * GL11.glGetString answers from here: a mod sees the context the engine draws with, whatever version that is. */
package slopcraft.forge.client;

public final class GLInfo {
    private GLInfo() {}

    private static String[] strings;            // vendor, renderer, version, extensions (the engine's context)

    private static synchronized String[] load() {
        if (strings != null) return strings;
        String[] s;
        try { s = slopcraft.forge.Engine.glStrings(); } catch (Throwable t) { s = null; }
        // before the engine's window exists there is no context to ask: nothing until there is one, and nothing kept
        if (s == null || s.length < 4 || s[2] == null) return null;
        for (int i = 0; i < 4; i++) if (s[i] == null) s[i] = "";
        strings = s;
        return s;
    }

    /** whether the engine's context has been asked yet */
    public static boolean ready() { return load() != null; }

    /** an extension the context names */
    public static boolean has(String name) {
        String[] s = load();
        if (s == null) return false;
        for (String e : s[3].trim().split("\\s+")) if (e.equals(name)) return true;
        return false;
    }

    /** glGetString: GL_VENDOR, GL_RENDERER, GL_VERSION, GL_EXTENSIONS (null for another name, or with no context, as
     *  GL answers) */
    public static String string(int name) {
        String[] s = load();
        if (s == null) return null;
        switch (name) {
            case 7936: return s[0];
            case 7937: return s[1];
            case 7938: return s[2];
            case 7939: return s[3];
            default: return null;
        }
    }
}

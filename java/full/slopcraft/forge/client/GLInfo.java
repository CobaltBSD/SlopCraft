/* GLInfo - what OpenGL a Forge mod has in this layer: LWJGL's GLContext.getCapabilities and GL11.glGetString answer
 * from here (java/full/org/lwjgl/opengl).
 *
 * A mod's GL calls do not reach a GL context in the JVM: they are recorded (Draw, GuiOps) and the engine replays
 * them in its own context. So the capabilities a mod sees are the engine's context's - its version and its
 * extension string, asked of the driver on the game's thread (Engine.glStrings) - as far as the recording carries
 * them:
 *   - the core versions up to 1.4, whose calls the layer's GL11..GL14 stand-ins record (blend colour and equation,
 *     separate blend factors, the texture environment, multitexturing as the engine's light map);
 *   - an extension the context has that adds no entry points of its own (it changes what existing calls accept:
 *     NV_fog_distance's fog mode, texture formats, non-power-of-two textures, the env combine modes);
 *   - not GL 1.5 and later, nor an extension with entry points (vertex and pixel buffers, framebuffers, shaders,
 *     queries): those make objects in a context the JVM does not have, so they report false, and a mod takes the
 *     path it has for a card without them - vanilla's own fallbacks (OpenGlHelper's flags follow from these).
 * glGetString(GL_VERSION) says the same: "1.4.0" when the context has more, with the driver's own string after it. */
package slopcraft.forge.client;

import java.util.LinkedHashSet;
import java.util.Set;

public final class GLInfo {
    private GLInfo() {}

    private static String[] strings;            // vendor, renderer, version, extensions (the engine's context)
    private static Set<String> extensions;      // the ones reported
    private static int version;                 // major * 10 + minor, at most 14

    private static synchronized void load() {
        if (strings != null) return;
        version = 11;
        String[] s = null;
        try { s = slopcraft.forge.Engine.glStrings(); } catch (Throwable t) { s = null; }
        // before the engine's window exists (a mod's pre-initialisation runs before it here) there is no context to
        // ask: GL 1.1 and no extensions until there is one, and nothing kept
        boolean known = s != null && s.length >= 4 && s[2] != null;
        if (!known) s = new String[] {"", "", "1.1.0", ""};
        for (int i = 0; i < 4; i++) if (s[i] == null) s[i] = "";
        int major = 1, minor = 1;
        java.util.regex.Matcher m = java.util.regex.Pattern.compile("^(\\d+)\\.(\\d+)").matcher(s[2].trim());
        if (m.find()) { major = Integer.parseInt(m.group(1)); minor = Integer.parseInt(m.group(2)); }
        version = Math.min(14, major * 10 + Math.min(minor, 9));
        Set<String> ext = new LinkedHashSet<>();
        for (String e : s[3].trim().split("\\s+")) {
            if (e.isEmpty()) continue;
            if (org.lwjgl.opengl.ContextCapabilities.SC_ENTRY_POINTS.contains(e)) continue;   // its own calls: not carried
            ext.add(e);
        }
        extensions = ext;
        strings = s;
        if (!known) { STRINGS_UNKNOWN = s; strings = null; }
    }

    private static String[] STRINGS_UNKNOWN;

    /** whether the engine's context has been asked yet (GLContext keeps one ContextCapabilities from then on) */
    public static synchronized boolean ready() { load(); return strings != null; }

    /** OpenGL11 .. OpenGL45: the version is the engine context's, up to 1.4 */
    public static synchronized boolean version(int v) { load(); return v <= version; }

    /** an extension's flag: the context has it and it brings no entry points of its own */
    public static synchronized boolean has(String name) { load(); return extensions.contains(name); }

    /** glGetString: GL_VENDOR, GL_RENDERER, GL_VERSION, GL_EXTENSIONS (null for another name, as GL answers) */
    public static synchronized String string(int name) {
        load();
        String[] st = strings != null ? strings : STRINGS_UNKNOWN;
        switch (name) {
            case 7936: return st[0];
            case 7937: return st[1];
            case 7938: {
                String v = st[2].trim();
                return version >= 14 && !v.startsWith("1.4") ? "1.4.0 (" + v + ")" : v;
            }
            case 7939: return String.join(" ", extensions);
            default: return null;
        }
    }
}

/* LwjglBridge - what the LWJGL stand-ins (java/tools/ShimGen.java, emitLwjglStandIns) answer from the engine
 * instead of LWJGL's natives: the window's size, the clock, the clipboard. */
package slopcraft.forge;

public final class LwjglBridge {
    private LwjglBridge() {}

    private static int[] window() {
        int[] s = Engine.mouse();
        return s != null && s.length >= 5 ? s : null;
    }

    public static int displayWidth() { int[] s = window(); return s != null ? s[3] : 854; }
    public static int displayHeight() { int[] s = window(); return s != null ? s[4] : 480; }
    public static boolean yes() { return true; }
    public static float one() { return 1.0F; }
    public static String title() { return "Minecraft 1.12.2"; }
    public static org.lwjgl.opengl.DisplayMode displayMode() { return new org.lwjgl.opengl.DisplayMode(displayWidth(), displayHeight()); }

    public static long time() { return System.nanoTime() / 1000000L; }
    public static long timerResolution() { return 1000L; }
    public static String version() { return "2.9.4"; }
    public static boolean is64Bit() { return System.getProperty("os.arch", "").contains("64"); }
    public static String clipboard() { return Engine.clipboard(); }
}

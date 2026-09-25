/* Native - every method the C side implements for the Java side (src/forge/forge_native.c registers them with
 * RegisterNatives when the JVM starts, so nothing here depends on a generated header or on System.loadLibrary).
 *
 * This is the whole of the Java -> C boundary: the Java half of the Forge layer talks to the engine through these
 * and nothing else. It is deliberately tiny at the moment - see Registrar for what a full Forge layer would need
 * and docs/manual/ch/19-forge.tex for why that is not written yet. */
package slopcraft.forge;

public final class Native {
    private Native() {}

    /** One line into the game's log. level: 0 info, 1 warning, 2 error. */
    public static native void log(int level, String msg);

    /** The client's version string, for the mods screen and for @Mod acceptedMinecraftVersions. */
    public static native String gameVersion();
}

/* Stub - what a generated member calls: the Forge API shim's "this is not wired to the engine yet".
 *
 * java/tools/ShimGen.java generates every vanilla and Forge member a mod can link against. Most of them do nothing
 * yet - a method returns its type's zero value - and each one calls hit() with its own number first. The first
 * time a given member is reached, one line goes to the log naming it; after that the call is one array read. That
 * is the whole point: a mod that works around a missing behaviour still loads, and the log says exactly which
 * members real mods reach, which is the order to wire them in.
 *
 * -Dslopcraft.forge.strictStubs=true turns the first hit of each member into an UnsupportedOperationException
 * instead, for finding out what a mod needs with nothing papered over. */
package slopcraft.forge;

public final class Stub {
    private Stub() {}

    private static final boolean STRICT = Boolean.getBoolean("slopcraft.forge.strictStubs");
    private static boolean[] seen = new boolean[1 << 16];
    private static int hits;

    public static void hit(int id) {
        if (id < 0) return;
        boolean[] s = seen;
        if (id < s.length && s[id]) return;
        record(id);
    }

    private static synchronized void record(int id) {
        if (id >= seen.length) {
            boolean[] n = new boolean[Math.max(id + 1, seen.length * 2)];
            System.arraycopy(seen, 0, n, 0, seen.length);
            seen = n;
        }
        if (seen[id]) return;
        seen[id] = true;
        hits++;
        String what = StubNames.of(id);
        if (STRICT) throw new UnsupportedOperationException("not wired to the engine yet: " + what);
        Host.log(1, "forge: unwired API reached (" + hits + "): " + what);
    }

    /** How many distinct unwired members have been reached so far; for the mod list screen and the tests. */
    public static synchronized int distinctHits() { return hits; }

    /* The zero value of each type, as a method call rather than a literal: a generated final field initialised
     * with these is not a compile-time constant, so nothing compiled against it inlines the zero (ShimGen). */
    public static boolean Z() { return false; }
    public static byte B() { return 0; }
    public static char C() { return 0; }
    public static short S() { return 0; }
    public static int I() { return 0; }
    public static long J() { return 0L; }
    public static float F() { return 0.0F; }
    public static double D() { return 0.0D; }
    public static String str() { return null; }
}

/* SkippedJars - the jars in <gamedir>/mods the layer leaves out: jars compiled for a newer Java than the one the
 * layer runs on.
 *
 * Every place of the layer that lists mods/ - Coremods, ModAccessTransformer, ModLoader - asks this, so a skipped jar
 * is neither scanned, nor on the class path, nor a coremod. Only JDK classes: ModAccessTransformer asks before the
 * rest of the layer is loaded (the log line goes through Host by name).
 *
 * JAVA 8 ONLY. The layer runs on Java 8, which defines class files up to version 52. A jar built for a newer Java
 * (class file version 53 for Java 9, 65 for Java 21) cannot have one of its classes defined: without this check the
 * first one fails with UnsupportedClassVersionError wherever it is first reached (a coremod's plugin, the @Mod
 * class's construction, the middle of a registry event), as it does under Forge on Java 8. Such a jar is refused
 * whole, before it is put on the class path, with one line in the log and its reason on the Mods screen (refused(),
 * Host.modList).
 *
 * A jar is built for a newer Java when the class its manifest names as its coremod or tweaker is, or when at least
 * half of its classes are; the first SAMPLE class entries are read (8 bytes of each), as reading every header of a
 * pack's jars took seconds (4 s for the 42 jars of the test corpus). A Java 8 jar may carry a few newer classes that
 * nothing loads - JEI 4.22 has one Java 21 class, java/mezz/jei/config/Tags - and loads as it always has.
 * module-info.class and META-INF/ (a multi-release jar's classes for newer Javas, under META-INF/versions/, which
 * Java 8 never reads) do not count. */
package slopcraft.forge;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.util.Collections;
import java.util.Enumeration;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.jar.Attributes;
import java.util.jar.JarFile;
import java.util.jar.Manifest;
import java.util.zip.ZipEntry;

public final class SkippedJars {
    private SkippedJars() {}

    /** the newest class file version Java 8 defines */
    public static final int JAVA8_CLASS_VERSION = 52;
    /** how many class files of a jar are read for their version, at most */
    static final int SAMPLE = 48;

    /** True when the layer refuses this jar (classes newer than Java 8's). */
    public static boolean skipped(File f) {
        return refusal(f) != null;
    }

    /* the verdict on each jar, by its path, length and time: "" (fine) or why it is refused */
    private static final Map<String, String> VERDICT = new HashMap<>();
    private static final Map<File, String> REFUSED = new LinkedHashMap<>();

    /** The jars refused for their class file version, each with the reason, in the order they were met. */
    public static synchronized Map<File, String> refused() { return Collections.unmodifiableMap(new LinkedHashMap<>(REFUSED)); }

    /** Why the layer cannot load this jar, or null when it can: built for a Java newer than 8. */
    public static synchronized String refusal(File jar) {
        String key = jar.getAbsolutePath() + "|" + jar.length() + "|" + jar.lastModified();
        String had = VERDICT.get(key);
        if (had != null) return had.isEmpty() ? null : had;
        String why = null;
        try {
            why = examine(jar);
        } catch (IOException | RuntimeException e) {
            why = null;           // not a jar the layer can read: the loader says so where it opens it
        }
        if (why != null) {
            REFUSED.put(jar.getAbsoluteFile(), why);
            log("forge: " + jar.getName() + " is " + why);
        }
        VERDICT.put(key, why == null ? "" : why);
        return why;
    }

    private static String examine(File jar) throws IOException {
        if (!jar.isFile()) return null;
        try (JarFile jf = new JarFile(jar, false)) {
            Manifest mf = jf.getManifest();
            Attributes a = mf == null ? null : mf.getMainAttributes();
            // the class the jar starts from, when its manifest names one: a coremod's plugin, a tweaker
            for (String k : new String[] {"FMLCorePlugin", "TweakClass"}) {
                String c = a == null ? null : a.getValue(k);
                if (c == null || c.trim().isEmpty()) continue;
                String n = c.trim().replace('.', '/') + ".class";
                int v = major(jf, jf.getEntry(n));
                if (v > JAVA8_CLASS_VERSION) return reason(v, n + ", its " + k);
            }
            int read = 0, newer = 0, newest = 0;
            String which = null;
            for (Enumeration<? extends ZipEntry> en = jf.entries(); en.hasMoreElements() && read < SAMPLE; ) {
                ZipEntry e = en.nextElement();
                String n = e.getName();
                if (e.isDirectory() || !n.endsWith(".class") || n.startsWith("META-INF/") || n.endsWith("module-info.class")) continue;
                int v = major(jf, e);
                if (v <= 0) continue;
                read++;
                if (v > JAVA8_CLASS_VERSION) {
                    newer++;
                    if (v > newest) { newest = v; which = n; }
                }
            }
            if (read > 0 && newer * 2 >= read) return reason(newest, which + ", and " + newer + " of the " + read + " classes read");
            return null;
        }
    }

    private static String reason(int major, String where) {
        return "compiled for Java " + javaOf(major) + " (class file version " + major + ": " + where + "), and this layer runs on Java 8"
               + " (class files up to " + JAVA8_CLASS_VERSION + "), so the jar is not loaded; the mod needs a build for Java 8";
    }

    /** a class entry's major version, or 0 when it is not a class file */
    private static int major(JarFile jf, ZipEntry e) throws IOException {
        if (e == null) return 0;
        byte[] h = new byte[8];
        try (InputStream in = jf.getInputStream(e)) {
            int got = 0;
            for (int r; got < 8 && (r = in.read(h, got, 8 - got)) > 0; ) got += r;
            if (got < 8 || (h[0] & 0xFF) != 0xCA || (h[1] & 0xFF) != 0xFE || (h[2] & 0xFF) != 0xBA || (h[3] & 0xFF) != 0xBE) return 0;
            return ((h[6] & 0xFF) << 8) | (h[7] & 0xFF);
        }
    }

    /** the Java release a class file version is: 49 to 52 are Java 5 to 8, and from 53 on each is the next Java */
    static String javaOf(int major) {
        return major >= 49 ? String.valueOf(major - 44) : "1." + Math.max(1, major - 44);
    }

    /** a warning in the client's log: Host's, reached by name (see the header) */
    private static void log(String msg) {
        try {
            Class.forName("slopcraft.forge.Host").getMethod("log", int.class, String.class).invoke(null, 2, msg);
        } catch (Throwable t) {
            System.err.println(msg);
        }
    }
}

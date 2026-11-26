/* AsmFromJdk - ASM's tree, commons, util and analysis packages for Forge coremods: ASM 9.6's own jars when the
 * build has them (tools/asm-9.6, --jars), else out of the JDK itself.
 *
 * With --jars DIR holding asm-tree, asm-commons, asm-util and asm-analysis 9.6 (Maven Central's org.ow2.asm, the
 * same release as the core jar on the class path), their classes are copied as they are, module-info left out:
 * ASM 9.6 is what Mixin 0.8 needs, and its class files are Java 5's, which Java 8 loads. Without them, the JDK:
 *
 * A coremod's IClassTransformer is written against org.objectweb.asm, nearly always its tree API (ClassNode,
 * MethodNode, InsnList), which Forge ships as asm-all. The class path here carries ASM's core (asm-9.6.jar) and no
 * more; but the Java 8 JDK has a copy of all of ASM inside it, as jdk.internal.org.objectweb.asm in jre/lib/rt.jar
 * (ASM 5.0, which reads Java 8's class files). This copies the packages the core jar lacks out of the running JDK
 * and renames them to org.objectweb.asm.* - no download, and no ASM needed to do it: the rename is a rewrite of the
 * class files' constant pools, the same renaming ASM's ClassRemapper would do.
 *
 *   java AsmFromJdk out.jar [--jars DIR] [--also DIR]
 *
 * ASM 5.0 is older than what Mixin 0.8 needs (ASM 7's nest members: ClassNode.nestHostClass), so a mod that brings
 * Mixin 0.8 does not apply its mixins; the build says so.
 *
 * --also DIR adds the jdk/internal/org/objectweb/asm classes under DIR, renamed the same way, where the JDK's ASM
 * lacks them: that is java/tools/jdk8's ClassRemapper and its companions, so a coremod finds them. */
import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Enumeration;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.TreeMap;
import java.util.jar.JarEntry;
import java.util.jar.JarOutputStream;
import java.util.stream.Stream;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

public final class AsmFromJdk {
    private static final String FROM = "jdk/internal/org/objectweb/asm/", TO = "org/objectweb/asm/";
    // the core (org.objectweb.asm itself) comes from asm-9.6.jar; these are what it lacks
    private static final String[] PACKAGES = {"tree", "commons", "util", "signature"};

    public static void main(String[] args) throws IOException {
        String out = null, also = null, jars = null;
        for (int i = 0; i < args.length; i++) {
            if (args[i].equals("--also") && i + 1 < args.length) also = args[++i];
            else if (args[i].equals("--jars") && i + 1 < args.length) jars = args[++i];
            else if (out == null) out = args[i];
            else usage();
        }
        if (out == null) usage();
        if (jars != null && fromJars(Paths.get(jars), out)) return;
        Map<String, byte[]> classes = new TreeMap<>();   // by name under FROM, e.g. tree/ClassNode.class
        String from = readJdk(classes);
        if (also != null && Files.isDirectory(Paths.get(also).resolve(FROM))) {
            Path base = Paths.get(also).resolve(FROM);
            Map<String, byte[]> extra = new TreeMap<>();
            readDir(base, base, extra);
            for (Map.Entry<String, byte[]> e : extra.entrySet()) classes.putIfAbsent(e.getKey(), e.getValue());
        }
        int n = 0;
        try (OutputStream o = Files.newOutputStream(Paths.get(out)); JarOutputStream jar = new JarOutputStream(o)) {
            for (Map.Entry<String, byte[]> e : classes.entrySet()) {
                ClassFile c = new ClassFile(e.getKey(), e.getValue());
                jar.putNextEntry(new JarEntry(TO + c.entry));
                jar.write(c.write());
                jar.closeEntry();
                n++;
            }
        }
        System.err.println("asm: the JDK's ASM is 5.0, and mods that bring Mixin 0.8 (it needs ASM 7) will not apply their mixins:"
                + " put asm-tree, asm-commons, asm-util and asm-analysis 9.6 from Maven Central in tools/asm-9.6");
        System.out.println("asm: " + n + " classes of the JDK's ASM (" + from + ") as org.objectweb.asm.* in " + out);
    }

    /* ASM 9.6's own jars: every org/objectweb/asm class of the four, unchanged. False (and nothing written) when DIR
     * lacks one of them, so the JDK's copy is the fallback. */
    private static boolean fromJars(Path dir, String out) throws IOException {
        String[] names = {"asm-tree", "asm-commons", "asm-util", "asm-analysis"};
        List<Path> found = new ArrayList<>();
        for (String n : names) {
            Path p = dir.resolve(n + "-9.6.jar");
            if (!Files.isRegularFile(p)) {
                System.err.println("asm: no " + p + ", so the JDK's ASM it is");
                return false;
            }
            found.add(p);
        }
        Map<String, byte[]> classes = new TreeMap<>();
        for (Path p : found) {
            try (ZipFile z = new ZipFile(p.toFile())) {
                for (Enumeration<? extends ZipEntry> en = z.entries(); en.hasMoreElements(); ) {
                    ZipEntry e = en.nextElement();
                    if (!e.getName().startsWith(TO) || !e.getName().endsWith(".class")) continue;
                    try (InputStream in = z.getInputStream(e)) { classes.put(e.getName(), readAll(in)); }
                }
            }
        }
        try (OutputStream o = Files.newOutputStream(Paths.get(out)); JarOutputStream jar = new JarOutputStream(o)) {
            for (Map.Entry<String, byte[]> e : classes.entrySet()) {
                jar.putNextEntry(new JarEntry(e.getKey()));
                jar.write(e.getValue());
                jar.closeEntry();
            }
        }
        System.out.println("asm: " + classes.size() + " classes of ASM 9.6 (" + dir + ") in " + out);
        return true;
    }

    private static void usage() {
        System.err.println("usage: AsmFromJdk out.jar [--jars DIR] [--also DIR]");
        System.exit(2);
    }

    /* the JDK's copy, in rt.jar */
    private static String readJdk(Map<String, byte[]> classes) throws IOException {
        String version = "Java " + System.getProperty("java.version");
        File rt = new File(System.getProperty("java.home"), "lib/rt.jar");
        if (!rt.isFile()) throw new IOException("no " + rt + ": this is not a Java 8 JDK, the only one the build takes");
        Set<String> found = new HashSet<>();
        try (ZipFile z = new ZipFile(rt)) {
            for (Enumeration<? extends ZipEntry> en = z.entries(); en.hasMoreElements(); ) {
                ZipEntry e = en.nextElement();
                String name = e.getName();
                if (!name.startsWith(FROM) || !name.endsWith(".class")) continue;
                String rel = name.substring(FROM.length());
                for (String p : PACKAGES) {
                    if (!rel.startsWith(p + "/")) continue;
                    try (InputStream in = z.getInputStream(e)) { classes.put(rel, readAll(in)); }
                    found.add(p);
                }
            }
        }
        for (String p : PACKAGES) if (!found.contains(p)) System.err.println("asm: this JDK has no " + FROM + p);
        return version + ", rt.jar";
    }

    private static void readDir(Path base, Path dir, Map<String, byte[]> classes) throws IOException {
        List<Path> files = new ArrayList<>();
        try (Stream<Path> s = Files.walk(dir)) { s.filter(f -> f.toString().endsWith(".class")).forEach(files::add); }
        for (Path f : files) classes.put(base.relativize(f).toString().replace('\\', '/'), Files.readAllBytes(f));
    }

    private static byte[] readAll(InputStream in) throws IOException {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        byte[] buf = new byte[8192];
        for (int n; (n = in.read(buf)) > 0; ) out.write(buf, 0, n);
        return out.toByteArray();
    }

    /* One class file: its constant pool, and the rest as bytes. */
    private static final class ClassFile {
        final String entry;
        final int minor, version;
        final int[] tag;
        final Object[] value;            // String for Utf8, int[] for references, byte[] for numbers
        final boolean[] literal;         // a Utf8 that a String constant uses: text, kept as it is
        final byte[] rest;               // everything after the constant pool

        ClassFile(String entry, byte[] b) throws IOException {
            this.entry = entry;
            DataInputStream in = new DataInputStream(new ByteArrayInputStream(b));
            if (in.readInt() != 0xCAFEBABE) throw new IOException(entry + ": not a class file");
            minor = in.readUnsignedShort();
            version = in.readUnsignedShort();
            int n = in.readUnsignedShort();
            tag = new int[n];
            value = new Object[n];
            literal = new boolean[n];
            for (int i = 1; i < n; i++) {
                int t = in.readUnsignedByte();
                tag[i] = t;
                switch (t) {
                    case 1: value[i] = in.readUTF(); break;
                    case 3: case 4: { byte[] v = new byte[4]; in.readFully(v); value[i] = v; break; }
                    case 5: case 6: { byte[] v = new byte[8]; in.readFully(v); value[i] = v; i++; break; }
                    case 7: case 8: case 16: value[i] = new int[] {in.readUnsignedShort()}; break;
                    case 9: case 10: case 11: case 12: case 18:
                        value[i] = new int[] {in.readUnsignedShort(), in.readUnsignedShort()}; break;
                    case 15: value[i] = new int[] {in.readUnsignedByte(), in.readUnsignedShort()}; break;
                    default: throw new IOException(entry + ": constant pool tag " + t + ", which Java 8 cannot load");
                }
            }
            for (int i = 1; i < n; i++) if (tag[i] == 8) literal[((int[]) value[i])[0]] = true;
            rest = Arrays.copyOfRange(b, b.length - in.available(), b.length);
        }

        String utf(int i) { return (String) value[i]; }

        byte[] write() throws IOException {
            ByteArrayOutputStream bo = new ByteArrayOutputStream(rest.length + 4096);
            DataOutputStream o = new DataOutputStream(bo);
            o.writeInt(0xCAFEBABE);
            o.writeShort(minor);
            o.writeShort(version);
            o.writeShort(tag.length);
            for (int i = 1; i < tag.length; i++) {
                int t = tag[i];
                o.writeByte(t);
                switch (t) {
                    // every class name, descriptor and signature: what ClassRemapper renames (string literals it does not)
                    case 1: o.writeUTF(literal[i] ? utf(i) : utf(i).replace(FROM, TO)); break;
                    case 3: case 4: o.write((byte[]) value[i]); break;
                    case 5: case 6: o.write((byte[]) value[i]); i++; break;
                    case 7: case 8: case 16: o.writeShort(((int[]) value[i])[0]); break;
                    case 15: o.writeByte(((int[]) value[i])[0]); o.writeShort(((int[]) value[i])[1]); break;
                    default: o.writeShort(((int[]) value[i])[0]); o.writeShort(((int[]) value[i])[1]); break;
                }
            }
            o.write(rest);
            o.flush();
            return bo.toByteArray();
        }
    }
}

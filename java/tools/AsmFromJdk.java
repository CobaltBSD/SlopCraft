/* AsmFromJdk - ASM's tree, commons, util and signature packages for Forge coremods, out of the JDK itself.
 *
 * A coremod's IClassTransformer is written against org.objectweb.asm, nearly always its tree API (ClassNode,
 * MethodNode, InsnList), which Forge ships as asm-all. The class path here carries ASM's core (asm-9.6.jar) and no
 * more; but every JDK since 8 has a copy of all of ASM inside it, as jdk.internal.org.objectweb.asm: in the module
 * image's java.base on Java 9 and newer (ASM 8 or later, which reads every class file a 1.12.2 mod has), in
 * jre/lib/rt.jar on Java 8 (ASM 5.0, which reads Java 8's). This copies the packages the core jar lacks out of the
 * running JDK and renames them to org.objectweb.asm.* - no download, and no ASM needed to do it: the rename is a
 * rewrite of the class files' constant pools, the same renaming ASM's ClassRemapper would do.
 *
 *   java AsmFromJdk out.jar [--also DIR] [--search DIR]...
 *
 * Java 8's own copy is ASM 5.0, older than what Mixin needs (ASM 7's nest members: ClassNode.nestHostClass). So on
 * Java 8 the newest JDK 9+ found under a --search directory (tools/ in this tree: its jdk-* and jre-* homes) is read
 * instead, through that JDK's own lib/jrt-fs.jar, which is built to run on Java 8 - the same ASM a build on that JDK
 * would take. With none there, Java 8's ASM 5.0 is used, and the build says what that costs.
 *
 * --also DIR adds the jdk/internal/org/objectweb/asm classes under DIR, renamed the same way, where the ASM read
 * lacks them: on Java 8 with ASM 5.0 that is java/tools/jdk8's ClassRemapper and its companions, so a coremod finds
 * them whichever JDK built the jar.
 *
 * The classes must load on Java 8 whichever JDK built the jar: a shim built on JDK 17 runs on Java 8 as well. So a
 * class file newer than Java 8's (version 52) is lowered to 52, which for the JDK's ASM - Java 5 source, compiled by
 * the JDK's own javac - changes nothing but what javac 11 and newer do with nests: the NestHost/NestMembers
 * attributes are dropped, and a private member another class of the same nest uses is made package-private (a nest
 * is one source file, so one package), as javac before 11 did with an accessor. Anything Java 8 could not run at all
 * (a CONSTANT_Dynamic, a private interface method another class calls, a module) stops the tool rather than making
 * a jar that fails later.
 *
 * One more thing does not survive the move to asm-9.6's core: the newest JDKs' util package (Textifier,
 * TraceClassVisitor, CheckClassAdapter) asks for ASM9_EXPERIMENTAL, an API level ASM 9 itself no longer accepts. It is
 * the API ASM 9 released as ASM9, so that constant is written as ASM9. */
import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.URI;
import java.nio.file.FileSystem;
import java.nio.file.FileSystems;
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
    private static final int JAVA8 = 52;
    private static final int ACC_PRIVATE = 0x0002, ACC_INTERFACE = 0x0200;
    private static final int ASM9_EXPERIMENTAL = 0x01090000, ASM9 = 0x00090000;

    private static final List<String> SEARCH = new ArrayList<>();

    public static void main(String[] args) throws IOException {
        String out = null, also = null;
        for (int i = 0; i < args.length; i++) {
            if (args[i].equals("--also") && i + 1 < args.length) also = args[++i];
            else if (args[i].equals("--search") && i + 1 < args.length) SEARCH.add(args[++i]);
            else if (out == null) out = args[i];
            else usage();
        }
        if (out == null) usage();
        Map<String, byte[]> classes = new TreeMap<>();   // by name under FROM, e.g. tree/ClassNode.class
        String from = readJdk(classes);
        if (also != null && Files.isDirectory(Paths.get(also).resolve(FROM))) {
            Path base = Paths.get(also).resolve(FROM);
            Map<String, byte[]> extra = new TreeMap<>();
            readDir(base, base, extra);
            for (Map.Entry<String, byte[]> e : extra.entrySet()) classes.putIfAbsent(e.getKey(), e.getValue());
        }
        List<ClassFile> parsed = new ArrayList<>();
        for (Map.Entry<String, byte[]> e : classes.entrySet()) parsed.add(new ClassFile(e.getKey(), e.getValue()));
        // "owner name desc" of every member some other class refers to: a private one is made package-private
        Set<String> reached = new HashSet<>();
        for (ClassFile c : parsed) c.crossRefs(reached);
        int n = 0, lowered = 0, widened = 0;
        try (OutputStream o = Files.newOutputStream(Paths.get(out)); JarOutputStream jar = new JarOutputStream(o)) {
            for (ClassFile c : parsed) {
                if (c.version > JAVA8) { widened += c.lower(reached); lowered++; }
                jar.putNextEntry(new JarEntry(TO + c.entry));
                jar.write(c.write());
                jar.closeEntry();
                n++;
            }
        }
        System.out.println("asm: " + n + " classes of the JDK's ASM (" + from + ") as org.objectweb.asm.* in " + out
                           + (lowered > 0 ? "; " + lowered + " lowered to Java 8's class file version, " + widened
                                            + " nest-private member(s) made package-private" : ""));
    }

    private static void usage() {
        System.err.println("usage: AsmFromJdk out.jar [--also DIR]");
        System.exit(2);
    }

    /* the JDK's copy: the jrt: file system on Java 9 and newer, rt.jar on Java 8 (which has no jrt:) */
    private static String readJdk(Map<String, byte[]> classes) throws IOException {
        FileSystem jrt = null;
        try {
            jrt = FileSystems.getFileSystem(URI.create("jrt:/"));
        } catch (RuntimeException java8) { /* no jrt: provider */ }
        String version = "Java " + System.getProperty("java.version");
        if (jrt != null) {
            readImage(jrt, classes);
            return version + ", java.base";
        }
        // Java 8: a newer JDK's image, read through its own jrt-fs.jar
        File image = newestImage();
        if (image != null) {
            try {
                java.net.URLClassLoader l = new java.net.URLClassLoader(new java.net.URL[] {new File(image, "lib/jrt-fs.jar").toURI().toURL()});
                FileSystem fs = FileSystems.newFileSystem(URI.create("jrt:/"), java.util.Collections.singletonMap("java.home", image.getPath()), l);
                readImage(fs, classes);
                return version + "; ASM of " + image.getPath() + ", java.base";
            } catch (Exception | LinkageError e) {
                System.err.println("asm: could not read " + image + " (" + e + "); using Java 8's own ASM");
                classes.clear();
            }
        }
        System.err.println("asm: no JDK 9 or newer under " + SEARCH + ": Java 8's own ASM is 5.0, and mods that bring Mixin 0.8"
                           + " (it needs ASM 7) will not apply their mixins; put a JDK 9+ there, or build with one");
        File rt = new File(System.getProperty("java.home"), "lib/rt.jar");
        if (!rt.isFile()) throw new IOException("no jrt: file system and no " + rt + ": where is this JDK's ASM?");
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

    private static void readImage(FileSystem jrt, Map<String, byte[]> classes) throws IOException {
        Path base = jrt.getPath("/modules/java.base/" + FROM);
        for (String p : PACKAGES) {
            if (!Files.isDirectory(base.resolve(p))) { System.err.println("asm: this JDK has no " + FROM + p); continue; }
            readDir(base, base.resolve(p), classes);
        }
    }

    /** the JDK 9+ home under a --search directory with the highest feature version (its release file's
     *  JAVA_VERSION), one with lib/jrt-fs.jar and lib/modules; null for none */
    private static File newestImage() {
        File best = null;
        int bestV = 8;
        for (String s : SEARCH) {
            File[] homes = new File(s).listFiles();
            if (homes == null) continue;
            Arrays.sort(homes);
            for (File h : homes) {
                if (!new File(h, "lib/jrt-fs.jar").isFile() || !new File(h, "lib/modules").isFile()) continue;
                int v = 9;
                try {
                    for (String line : Files.readAllLines(new File(h, "release").toPath())) {
                        if (!line.startsWith("JAVA_VERSION=")) continue;
                        String num = line.substring(13).replace("\"", "");
                        int dot = num.indexOf('.');
                        v = Integer.parseInt(dot > 0 ? num.substring(0, dot) : num);
                    }
                } catch (IOException | RuntimeException e) { /* a JDK 9+ all the same */ }
                if (v > bestV) { bestV = v; best = h; }
            }
        }
        return best;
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

    /* One class file: its constant pool, and the rest as bytes with the places in them that may change. */
    private static final class ClassFile {
        final String entry;
        final int minor;
        int version;
        final int[] tag;
        final Object[] value;            // String for Utf8, int[] for references, byte[] for numbers
        final boolean[] literal;         // a Utf8 that a String constant uses: text, kept as it is
        final byte[] rest;               // everything after the constant pool
        int access;
        String name;
        final List<int[]> members = new ArrayList<>();   // {offset of access_flags in rest, name index, desc index}
        final List<int[]> dropped = new ArrayList<>();   // {start, end} in rest of NestHost / NestMembers
        int classAttrCountAt, classAttrCount;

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
            access = u2(0);
            name = className(u2(2));
            int p = 6;
            p += 2 + 2 * u2(p);                                  // interfaces
            for (int kind = 0; kind < 2; kind++) {               // fields, then methods
                int count = u2(p);
                p += 2;
                for (int i = 0; i < count; i++) {
                    members.add(new int[] {p, u2(p + 2), u2(p + 4)});
                    int attrs = u2(p + 6);
                    p += 8;
                    for (int a = 0; a < attrs; a++) p += 6 + u4(p + 2);
                }
            }
            classAttrCountAt = p;
            classAttrCount = u2(p);
            p += 2;
            for (int a = 0; a < classAttrCount; a++) {
                int end = p + 6 + u4(p + 2);
                String an = utf(u2(p));
                if (an.equals("NestHost") || an.equals("NestMembers")) dropped.add(new int[] {p, end});
                if (an.equals("Module")) throw new IOException(entry + ": a module descriptor");
                p = end;
            }
        }

        int u2(int p) { return ((rest[p] & 0xFF) << 8) | (rest[p + 1] & 0xFF); }
        int u4(int p) { return (u2(p) << 16) | u2(p + 2); }
        String utf(int i) { return (String) value[i]; }
        String className(int i) { return utf(((int[]) value[i])[0]); }

        void crossRefs(Set<String> out) {
            for (int i = 1; i < tag.length; i++) {
                if (tag[i] != 9 && tag[i] != 10 && tag[i] != 11) continue;
                int[] ref = (int[]) value[i];
                String owner = className(ref[0]);
                if (owner.equals(name)) continue;
                int[] nt = (int[]) value[ref[1]];
                out.add(owner + " " + utf(nt[0]) + " " + utf(nt[1]));
            }
        }

        /* down to Java 8's class file version; returns how many members were made package-private */
        int lower(Set<String> reached) throws IOException {
            version = JAVA8;
            int widened = 0;
            for (int[] m : members) {
                int flags = u2(m[0]);
                if ((flags & ACC_PRIVATE) == 0 || !reached.contains(name + " " + utf(m[1]) + " " + utf(m[2]))) continue;
                if ((access & ACC_INTERFACE) != 0)
                    throw new IOException(entry + ": private interface member " + utf(m[1]) + " used by another class");
                flags &= ~ACC_PRIVATE;
                rest[m[0]] = (byte) (flags >> 8);
                rest[m[0] + 1] = (byte) flags;
                widened++;
            }
            return widened;
        }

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
                    case 3: {
                        byte[] v = (byte[]) value[i];
                        int k = ((v[0] & 0xFF) << 24) | ((v[1] & 0xFF) << 16) | ((v[2] & 0xFF) << 8) | (v[3] & 0xFF);
                        o.writeInt(k == ASM9_EXPERIMENTAL ? ASM9 : k);
                        break;
                    }
                    case 4: o.write((byte[]) value[i]); break;
                    case 5: case 6: o.write((byte[]) value[i]); i++; break;
                    case 7: case 8: case 16: o.writeShort(((int[]) value[i])[0]); break;
                    case 15: o.writeByte(((int[]) value[i])[0]); o.writeShort(((int[]) value[i])[1]); break;
                    default: o.writeShort(((int[]) value[i])[0]); o.writeShort(((int[]) value[i])[1]); break;
                }
            }
            byte[] r = rest.clone();
            int count = classAttrCount - dropped.size();
            r[classAttrCountAt] = (byte) (count >> 8);
            r[classAttrCountAt + 1] = (byte) count;
            int p = 0;
            for (int[] d : dropped) { o.write(r, p, d[0] - p); p = d[1]; }
            o.write(r, p, r.length - p);
            o.flush();
            return bo.toByteArray();
        }
    }
}

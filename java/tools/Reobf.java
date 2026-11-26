/*
 * Reobf - renames net.minecraft members from their MCP names to SRG names in compiled class files, the way a release
 * Forge mod is reobfuscated before it is published. Written from scratch for SlopCraft (no ASM, no SpecialSource).
 *
 * The shim (java/src) and the test mods (java/testmods) are written against MCP names so they are readable; after
 * javac, this tool rewrites every field / method declaration and reference whose owner (or an ancestor of the owner)
 * has an SRG name, so the shipped slopcraft-forge.jar exposes func_12345_a / field_12345_b exactly like the
 * deobfuscated-at-runtime Minecraft that real Forge mods link against.
 *
 * Usage:
 *   java Reobf --mcp tools/mcp | --map mappings.txt   [--emit-map out.txt]
 *              [--lib dir-or-jar]... --in classes-dir --out classes-dir
 *
 * Mapping source: tools/mcp/joined.srg (MD/FD lines give the SRG member of each deobfuscated class) + methods.csv /
 * fields.csv (SRG -> MCP names). --emit-map writes the subset used by the classes processed ("M owner name desc srg" /
 * "F owner name srg"), which --map reads back, so builds do not need tools/mcp.
 */
import java.io.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.util.*;
import java.util.jar.*;
import java.util.stream.*;

public class Reobf {
    /* "owner name desc" -> srg name, "owner name" -> srg name */
    static final Map<String, String> METHODS = new HashMap<>();
    static final Map<String, String> FIELDS = new HashMap<>();
    static final Set<String> MAPPED_OWNERS = new HashSet<>();
    static final TreeSet<String> USED = new TreeSet<>();
    static boolean CHECK;

    /* class hierarchy of everything we know about: internal name -> info */
    static final Map<String, ClassInfo> CLASSES = new HashMap<>();

    static final class ClassInfo {
        String name, superName;
        String[] interfaces;
        Set<String> methods = new HashSet<>();   /* name + desc */
        Set<String> fields = new HashSet<>();    /* name */
        Map<String, Integer> methodAccess = new HashMap<>();
    }

    public static void main(String[] args) throws Exception {
        String mcp = null, map = null, emit = null, in = null, out = null;
        List<String> libs = new ArrayList<>();
        for (int i = 0; i < args.length; i++) {
            switch (args[i]) {
                case "--mcp": mcp = args[++i]; break;
                case "--map": map = args[++i]; break;
                case "--emit-map": emit = args[++i]; break;
                case "--lib": libs.add(args[++i]); break;
                case "--in": in = args[++i]; break;
                case "--out": out = args[++i]; break;
                case "--check": CHECK = true; break;
                default: throw new IllegalArgumentException("unknown argument " + args[i]);
            }
        }
        if (in == null || out == null || (mcp == null && map == null)) {
            System.err.println("usage: Reobf (--mcp dir | --map file) [--emit-map file] [--lib path]... --in dir --out dir");
            System.exit(2);
        }
        if (mcp != null) loadMcp(Paths.get(mcp)); else loadMap(Paths.get(map));
        for (String l : libs) loadLib(Paths.get(l));
        Path inDir = Paths.get(in), outDir = Paths.get(out);
        List<Path> files;
        try (Stream<Path> s = Files.walk(inDir)) { files = s.filter(Files::isRegularFile).collect(Collectors.toList()); }
        Map<Path, byte[]> classes = new LinkedHashMap<>();
        for (Path p : files) {
            byte[] data = Files.readAllBytes(p);
            if (p.toString().endsWith(".class")) {
                classes.put(p, data);
                ClassInfo ci = scan(data);
                CLASSES.put(ci.name, ci);
            } else {
                Path dst = outDir.resolve(inDir.relativize(p).toString());
                Files.createDirectories(dst.getParent());
                Files.write(dst, data);
            }
        }
        int renamed = 0;
        for (Map.Entry<Path, byte[]> e : classes.entrySet()) {
            ClassFile cf = new ClassFile(e.getValue());
            renamed += cf.remap();
            Path dst = outDir.resolve(inDir.relativize(e.getKey()).toString());
            Files.createDirectories(dst.getParent());
            Files.write(dst, cf.write());
        }
        System.out.println("Reobf: " + classes.size() + " classes, " + renamed + " member names changed");
        if (emit != null) {
            Path ep = Paths.get(emit);
            if (ep.getParent() != null) Files.createDirectories(ep.getParent());
            // LF on every system (Files.write(path, lines) would use CRLF on Windows): the map is a tracked file,
            // and a copy of the tree taken to a Unix system must build unchanged
            StringBuilder sb = new StringBuilder();
            for (String line : USED) sb.append(line).append('\n');
            Files.write(ep, sb.toString().getBytes(StandardCharsets.UTF_8));
        }
    }

    /* ------------------------------------------------------------------ mappings */
    static Map<String, String> readCsv(Path p) throws IOException {
        Map<String, String> m = new HashMap<>();
        for (String line : Files.readAllLines(p, StandardCharsets.UTF_8)) {
            int a = line.indexOf(','), b = a < 0 ? -1 : line.indexOf(',', a + 1);
            if (a <= 0 || b < 0) continue;
            m.put(line.substring(0, a), line.substring(a + 1, b));
        }
        return m;
    }

    static void loadMcp(Path dir) throws IOException {
        Map<String, String> mnames = readCsv(dir.resolve("methods.csv"));
        Map<String, String> fnames = readCsv(dir.resolve("fields.csv"));
        for (String line : Files.readAllLines(dir.resolve("joined.srg"), StandardCharsets.UTF_8)) {
            if (line.startsWith("MD: ")) {
                String[] f = line.substring(4).trim().split(" ");
                if (f.length < 4) continue;
                String full = f[2], desc = f[3];
                int slash = full.lastIndexOf('/');
                String owner = full.substring(0, slash), srg = full.substring(slash + 1);
                String mcpName = mnames.getOrDefault(srg, srg);
                METHODS.put(owner + " " + mcpName + " " + desc, srg);
                MAPPED_OWNERS.add(owner);
            } else if (line.startsWith("FD: ")) {
                String[] f = line.substring(4).trim().split(" ");
                if (f.length < 2) continue;
                String full = f[1];
                int slash = full.lastIndexOf('/');
                String owner = full.substring(0, slash), srg = full.substring(slash + 1);
                String mcpName = fnames.getOrDefault(srg, srg);
                FIELDS.put(owner + " " + mcpName, srg);
                MAPPED_OWNERS.add(owner);
            }
        }
    }

    static void loadMap(Path file) throws IOException {
        for (String line : Files.readAllLines(file, StandardCharsets.UTF_8)) {
            String[] f = line.trim().split(" ");
            if (f.length == 5 && f[0].equals("M")) { METHODS.put(f[1] + " " + f[2] + " " + f[3], f[4]); MAPPED_OWNERS.add(f[1]); }
            else if (f.length == 4 && f[0].equals("F")) { FIELDS.put(f[1] + " " + f[2], f[3]); MAPPED_OWNERS.add(f[1]); }
        }
    }

    static void loadLib(Path p) throws IOException {
        if (Files.isDirectory(p)) {
            try (Stream<Path> s = Files.walk(p)) {
                for (Path f : (Iterable<Path>) s.filter(x -> x.toString().endsWith(".class"))::iterator) {
                    ClassInfo ci = scan(Files.readAllBytes(f));
                    CLASSES.putIfAbsent(ci.name, ci);
                }
            }
        } else {
            try (JarFile jf = new JarFile(p.toFile())) {
                for (JarEntry e : Collections.list(jf.entries())) {
                    if (!e.getName().endsWith(".class")) continue;
                    try (InputStream is = jf.getInputStream(e)) {
                        ClassInfo ci = scan(readAll(is));
                        CLASSES.putIfAbsent(ci.name, ci);
                    }
                }
            }
        }
    }

    static byte[] readAll(InputStream is) throws IOException {
        ByteArrayOutputStream bo = new ByteArrayOutputStream();
        byte[] buf = new byte[8192];
        int n;
        while ((n = is.read(buf)) > 0) bo.write(buf, 0, n);
        return bo.toByteArray();
    }

    /* ------------------------------------------------------------------ member resolution */
    /* SRG name of method (name, desc) as seen from owner: the first class up the hierarchy (superclasses first, then
     * interfaces, depth first) that has a mapping for it. Declarations without a mapping do not stop the walk, so a mod
     * method overriding Block.onBlockActivated picks up Block's SRG name. */
    static String resolveMethod(String owner, String name, String desc) {
        if (name.equals("<init>") || name.equals("<clinit>")) return null;
        return resolveMethod(owner, name, desc, new HashSet<>());
    }

    static String resolveMethod(String owner, String name, String desc, Set<String> seen) {
        if (owner == null || owner.startsWith("[") || !seen.add(owner)) return null;
        String srg = METHODS.get(owner + " " + name + " " + desc);
        if (srg != null) { USED.add("M " + owner + " " + name + " " + desc + " " + srg); return srg; }
        ClassInfo ci = CLASSES.get(owner);
        if (ci == null) return null;
        String r = resolveMethod(ci.superName, name, desc, seen);
        if (r != null) return r;
        for (String itf : ci.interfaces) {
            r = resolveMethod(itf, name, desc, seen);
            if (r != null) return r;
        }
        return null;
    }

    /* fields: the class that declares the field wins (a subclass field shadows); mapped if that owner has an SRG name */
    static String resolveField(String owner, String name) {
        Set<String> seen = new HashSet<>();
        Deque<String> q = new ArrayDeque<>();
        q.add(owner);
        while (!q.isEmpty()) {
            String c = q.poll();
            if (c == null || !seen.add(c)) continue;
            String srg = FIELDS.get(c + " " + name);
            if (srg != null) { USED.add("F " + c + " " + name + " " + srg); return srg; }
            ClassInfo ci = CLASSES.get(c);
            if (ci == null) continue;
            if (ci.fields.contains(name)) return null;
            q.add(ci.superName);
            q.addAll(Arrays.asList(ci.interfaces));
        }
        return null;
    }

    /* ------------------------------------------------------------------ class file model */
    static ClassInfo scan(byte[] data) {
        ClassFile cf = new ClassFile(data);
        ClassInfo ci = new ClassInfo();
        ci.name = cf.className(cf.thisClass);
        ci.superName = cf.superClass == 0 ? null : cf.className(cf.superClass);
        ci.interfaces = new String[cf.interfaces.length];
        for (int i = 0; i < cf.interfaces.length; i++) ci.interfaces[i] = cf.className(cf.interfaces[i]);
        for (Member m : cf.methods) { ci.methods.add(cf.utf(m.name) + cf.utf(m.desc)); ci.methodAccess.put(cf.utf(m.name) + cf.utf(m.desc), m.access); }
        for (Member f : cf.fields) ci.fields.add(cf.utf(f.name));
        return ci;
    }

    static final class Member {
        int access, name, desc;
        byte[] attrs;          /* raw attribute table (count + attributes) */
    }

    static final class ClassFile {
        int minor, major;
        /* constant pool: tag + raw payload bytes; index 0 unused, second slot of long/double is null */
        List<Integer> tags = new ArrayList<>();
        List<byte[]> payloads = new ArrayList<>();
        int access, thisClass, superClass;
        int[] interfaces;
        List<Member> fields = new ArrayList<>(), methods = new ArrayList<>();
        byte[] classAttrs;
        Map<String, Integer> utfIndex = new HashMap<>();
        Map<String, Integer> natIndex = new HashMap<>();

        ClassFile(byte[] d) {
            DataInputStream in = new DataInputStream(new ByteArrayInputStream(d));
            try {
                if (in.readInt() != 0xCAFEBABE) throw new IOException("not a class file");
                minor = in.readUnsignedShort();
                major = in.readUnsignedShort();
                int n = in.readUnsignedShort();
                tags.add(0); payloads.add(null);
                for (int i = 1; i < n; i++) {
                    int tag = in.readUnsignedByte();
                    byte[] p;
                    switch (tag) {
                        case 1: { int len = in.readUnsignedShort(); p = new byte[2 + len]; p[0] = (byte) (len >> 8); p[1] = (byte) len; in.readFully(p, 2, len); break; }
                        case 3: case 4: p = new byte[4]; in.readFully(p); break;
                        case 5: case 6: p = new byte[8]; in.readFully(p); break;
                        case 7: case 8: case 16: case 19: case 20: p = new byte[2]; in.readFully(p); break;
                        case 9: case 10: case 11: case 12: case 17: case 18: p = new byte[4]; in.readFully(p); break;
                        case 15: p = new byte[3]; in.readFully(p); break;
                        default: throw new IOException("bad constant pool tag " + tag);
                    }
                    tags.add(tag); payloads.add(p);
                    if (tag == 1) utfIndex.putIfAbsent(utf(i), i);
                    if (tag == 5 || tag == 6) { tags.add(0); payloads.add(null); i++; }
                }
                for (int i = 1; i < tags.size(); i++) if (tags.get(i) == 12) natIndex.putIfAbsent(u16(i, 0) + ":" + u16(i, 2), i);
                access = in.readUnsignedShort();
                thisClass = in.readUnsignedShort();
                superClass = in.readUnsignedShort();
                interfaces = new int[in.readUnsignedShort()];
                for (int i = 0; i < interfaces.length; i++) interfaces[i] = in.readUnsignedShort();
                readMembers(in, fields);
                readMembers(in, methods);
                classAttrs = readAttrs(in);
            } catch (IOException e) {
                throw new UncheckedIOException(e);
            }
        }

        static void readMembers(DataInputStream in, List<Member> out) throws IOException {
            int n = in.readUnsignedShort();
            for (int i = 0; i < n; i++) {
                Member m = new Member();
                m.access = in.readUnsignedShort();
                m.name = in.readUnsignedShort();
                m.desc = in.readUnsignedShort();
                m.attrs = readAttrs(in);
                out.add(m);
            }
        }

        static byte[] readAttrs(DataInputStream in) throws IOException {
            ByteArrayOutputStream bo = new ByteArrayOutputStream();
            DataOutputStream o = new DataOutputStream(bo);
            int n = in.readUnsignedShort();
            o.writeShort(n);
            for (int i = 0; i < n; i++) {
                o.writeShort(in.readUnsignedShort());
                int len = in.readInt();
                o.writeInt(len);
                byte[] b = new byte[len];
                in.readFully(b);
                o.write(b);
            }
            return bo.toByteArray();
        }

        int u16(int idx, int off) { byte[] p = payloads.get(idx); return ((p[off] & 0xFF) << 8) | (p[off + 1] & 0xFF); }

        String utf(int idx) {
            byte[] p = payloads.get(idx);
            try {
                DataInputStream in = new DataInputStream(new ByteArrayInputStream(p));
                return in.readUTF();
            } catch (IOException e) { throw new UncheckedIOException(e); }
        }

        String className(int classIdx) { return utf(u16(classIdx, 0)); }

        int addUtf(String s) {
            Integer i = utfIndex.get(s);
            if (i != null) return i;
            try {
                ByteArrayOutputStream bo = new ByteArrayOutputStream();
                new DataOutputStream(bo).writeUTF(s);
                tags.add(1); payloads.add(bo.toByteArray());
            } catch (IOException e) { throw new UncheckedIOException(e); }
            int idx = tags.size() - 1;
            utfIndex.put(s, idx);
            return idx;
        }

        int addNat(int nameIdx, int descIdx) {
            String k = nameIdx + ":" + descIdx;
            Integer i = natIndex.get(k);
            if (i != null) return i;
            tags.add(12); payloads.add(new byte[]{(byte) (nameIdx >> 8), (byte) nameIdx, (byte) (descIdx >> 8), (byte) descIdx});
            int idx = tags.size() - 1;
            natIndex.put(k, idx);
            return idx;
        }

        void setU16(int idx, int off, int v) { byte[] p = payloads.get(idx); p[off] = (byte) (v >> 8); p[off + 1] = (byte) v; }

        /* returns the number of renamed declarations + references */
        int remap() {
            int count = 0;
            String self = className(thisClass);
            /* references: Fieldref / Methodref / InterfaceMethodref */
            int n = tags.size();
            for (int i = 1; i < n; i++) {
                int tag = tags.get(i);
                if (tag != 9 && tag != 10 && tag != 11) continue;
                String owner = className(u16(i, 0));
                int nat = u16(i, 2);
                String name = utf(u16(nat, 0)), desc = utf(u16(nat, 2));
                String srg = tag == 9 ? resolveField(owner, name) : resolveMethod(owner, name, desc);
                if (srg == null || srg.equals(name)) continue;
                setU16(i, 2, addNat(addUtf(srg), u16(nat, 2)));
                count++;
            }
            /* invokedynamic lambdas: the NameAndType names the functional interface method */
            count += remapIndy();
            /* declarations */
            for (Member f : fields) {
                String srg = FIELDS.get(self + " " + utf(f.name));
                if (srg != null) { USED.add("F " + self + " " + utf(f.name) + " " + srg); f.name = addUtf(srg); count++; }
            }
            for (Member m : methods) {
                String name = utf(m.name), desc = utf(m.desc);
                if (name.startsWith("<")) continue;
                String srg = METHODS.get(self + " " + name + " " + desc);
                if (srg != null) USED.add("M " + self + " " + name + " " + desc + " " + srg);
                else if ((m.access & 0x000A) == 0) {   /* not private, not static: may override a mapped method */
                    ClassInfo ci = CLASSES.get(self);
                    Set<String> seen = new HashSet<>();
                    seen.add(self);
                    if (ci != null) {
                        srg = resolveMethod(ci.superName, name, desc, seen);
                        for (int k = 0; srg == null && k < ci.interfaces.length; k++) srg = resolveMethod(ci.interfaces[k], name, desc, seen);
                    }
                } else if ((m.access & 0x0008) != 0 && (m.access & 0x0002) == 0) {
                    /* static methods are not overridden; only a direct mapping applies (handled above) */
                }
                if (srg != null && !srg.equals(name)) { m.name = addUtf(srg); count++; }
                else if (srg == null && CHECK && MAPPED_OWNERS.contains(self)) {
                    /* a vanilla class member that did not map: usually a wrong descriptor in the shim (Forge's own
                     * overloads of vanilla names, e.g. Block.getLightValue(state, world, pos), are expected here) */
                    String pre = self + " " + name + " ";
                    for (String k : METHODS.keySet())
                        if (k.startsWith(pre)) { System.out.println("Reobf: unmapped " + self + "." + name + desc + " (vanilla has " + k.substring(pre.length()) + ")"); break; }
                }
            }
            return count;
        }

        /* BootstrapMethods attribute: LambdaMetafactory.metafactory / altMetafactory bootstraps; argument 0 is the
         * erased SAM MethodType, the indy descriptor's return type is the functional interface. */
        int remapIndy() {
            int count = 0;
            List<int[]> bsms = bootstrapMethods();
            if (bsms == null) return 0;
            int n = tags.size();
            for (int i = 1; i < n; i++) {
                if (tags.get(i) != 18) continue;
                int bsmIdx = u16(i, 0), nat = u16(i, 2);
                if (bsmIdx >= bsms.size()) continue;
                int[] bsm = bsms.get(bsmIdx);
                int mh = bsm[0];
                int ref = u16(mh, 1);
                String bsOwner = className(u16(ref, 0));
                if (!bsOwner.equals("java/lang/invoke/LambdaMetafactory") || bsm.length < 2) continue;
                String name = utf(u16(nat, 0)), idesc = utf(u16(nat, 2));
                String itf = idesc.substring(idesc.indexOf(')') + 1);
                if (!itf.startsWith("L")) continue;
                itf = itf.substring(1, itf.length() - 1);
                int mt = bsm[1];
                if (tags.get(mt) != 16) continue;
                String samDesc = utf(u16(mt, 0));
                String srg = resolveMethod(itf, name, samDesc);
                if (srg == null || srg.equals(name)) continue;
                setU16(i, 2, addNat(addUtf(srg), u16(nat, 2)));
                count++;
            }
            return count;
        }

        List<int[]> bootstrapMethods() {
            try {
                DataInputStream in = new DataInputStream(new ByteArrayInputStream(classAttrs));
                int n = in.readUnsignedShort();
                for (int i = 0; i < n; i++) {
                    int nameIdx = in.readUnsignedShort();
                    int len = in.readInt();
                    if (!utf(nameIdx).equals("BootstrapMethods")) { in.skipBytes(len); continue; }
                    int count = in.readUnsignedShort();
                    List<int[]> out = new ArrayList<>();
                    for (int k = 0; k < count; k++) {
                        int mh = in.readUnsignedShort();
                        int argc = in.readUnsignedShort();
                        int[] b = new int[1 + argc];
                        b[0] = mh;
                        for (int a = 0; a < argc; a++) b[1 + a] = in.readUnsignedShort();
                        out.add(b);
                    }
                    return out;
                }
            } catch (IOException e) { throw new UncheckedIOException(e); }
            return null;
        }

        byte[] write() {
            try {
                ByteArrayOutputStream bo = new ByteArrayOutputStream();
                DataOutputStream o = new DataOutputStream(bo);
                o.writeInt(0xCAFEBABE);
                o.writeShort(minor);
                o.writeShort(major);
                if (tags.size() > 65535) throw new IOException("constant pool overflow");
                o.writeShort(tags.size());
                for (int i = 1; i < tags.size(); i++) {
                    int tag = tags.get(i);
                    if (tag == 0) continue;
                    o.writeByte(tag);
                    o.write(payloads.get(i));
                }
                o.writeShort(access);
                o.writeShort(thisClass);
                o.writeShort(superClass);
                o.writeShort(interfaces.length);
                for (int i : interfaces) o.writeShort(i);
                writeMembers(o, fields);
                writeMembers(o, methods);
                o.write(classAttrs);
                return bo.toByteArray();
            } catch (IOException e) { throw new UncheckedIOException(e); }
        }

        static void writeMembers(DataOutputStream o, List<Member> ms) throws IOException {
            o.writeShort(ms.size());
            for (Member m : ms) {
                o.writeShort(m.access);
                o.writeShort(m.name);
                o.writeShort(m.desc);
                o.write(m.attrs);
            }
        }
    }
}

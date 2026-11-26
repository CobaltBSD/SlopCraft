/* Remap - the UNPATCHED vanilla 1.12.2 client jar (notch names) to MCP names, code included, for Oracle.java. No Forge
 * patch is applied: what runs is Mojang's own bytecode. Member names are looked up the way java/tools/ShimGen.java
 * does (joined.srg up the notch hierarchy, then fields.csv / methods.csv); lambdas' interface methods through the
 * functional interface. The signature files of the client jar are dropped (the classes no longer match them).
 *   javac -XDignore.symbol.file -d CLS tests/oracle/Remap.java java/tools/jdk8/*.java; java -cp CLS Remap CLIENT_JAR MCP_DIR OUT
 * on the Java 8 JDK, whose ASM (in rt.jar, which -XDignore.symbol.file lets javac see) is 5.0 and lacks ClassRemapper:
 * java/tools/jdk8 has it (tests/oracle/run.sh build does all this) */
import jdk.internal.org.objectweb.asm.ClassReader;
import jdk.internal.org.objectweb.asm.ClassWriter;
import jdk.internal.org.objectweb.asm.Type;
import jdk.internal.org.objectweb.asm.commons.ClassRemapper;
import jdk.internal.org.objectweb.asm.commons.Remapper;
import jdk.internal.org.objectweb.asm.tree.ClassNode;

import java.io.*;
import java.nio.file.*;
import java.util.*;
import java.util.zip.*;

public class Remap {
    static Map<String, String> notchClass = new HashMap<>(), notchField = new HashMap<>(), notchMethod = new HashMap<>(),
        srgToMcp = new HashMap<>();
    static Map<String, ClassNode> nodes = new HashMap<>();
    static Map<String, List<String>> methodsByOwnerName = new HashMap<>();

    public static void main(String[] a) throws Exception {
        String client = a[0], mcp = a[1], out = a[2];
        for (String line : Files.readAllLines(Paths.get(mcp, "joined.srg"))) {
            String[] p = line.split(" ");
            switch (p[0]) {
                case "CL:": notchClass.put(p[1], p[2]); break;
                case "FD:": notchField.put(p[1], p[2].substring(p[2].lastIndexOf('/') + 1)); break;
                case "MD:": {
                    notchMethod.put(p[1] + " " + p[2], p[3].substring(p[3].lastIndexOf('/') + 1));
                    methodsByOwnerName.computeIfAbsent(p[1], k -> new ArrayList<>()).add(p[3].substring(p[3].lastIndexOf('/') + 1));
                    break;
                }
            }
        }
        for (String f : new String[] {"fields.csv", "methods.csv"}) {
            List<String> lines = Files.readAllLines(Paths.get(mcp, f));
            for (int i = 1; i < lines.size(); i++) {
                String[] c = lines.get(i).split(",", 3);
                if (c.length >= 2) srgToMcp.put(c[0], c[1]);
            }
        }
        Map<String, byte[]> classes = new LinkedHashMap<>();
        Map<String, byte[]> res = new LinkedHashMap<>();
        try (ZipInputStream z = new ZipInputStream(new FileInputStream(client))) {
            for (ZipEntry e; (e = z.getNextEntry()) != null; ) {
                if (e.isDirectory()) continue;
                ByteArrayOutputStream bo = new ByteArrayOutputStream();
                byte[] buf = new byte[8192];
                for (int n; (n = z.read(buf)) > 0; ) bo.write(buf, 0, n);
                byte[] b = bo.toByteArray();
                if (e.getName().endsWith(".class")) classes.put(e.getName(), b);
                else if (!e.getName().startsWith("META-INF/")) res.put(e.getName(), b);
            }
        }
        for (byte[] b : classes.values()) {
            ClassNode cn = new ClassNode();
            new ClassReader(b).accept(cn, ClassReader.SKIP_CODE);
            nodes.put(cn.name, cn);
        }
        Remapper r = new R();
        try (ZipOutputStream z = new ZipOutputStream(new FileOutputStream(out))) {
            for (byte[] b : classes.values()) {
                ClassReader cr = new ClassReader(b);
                ClassWriter cw = new ClassWriter(0);
                cr.accept(new ClassRemapper(cw, r), 0);
                String name = r.map(cr.getClassName());
                z.putNextEntry(new ZipEntry(name + ".class"));
                z.write(cw.toByteArray());
                z.closeEntry();
            }
            for (Map.Entry<String, byte[]> e : res.entrySet()) {
                z.putNextEntry(new ZipEntry(e.getKey()));
                z.write(e.getValue());
                z.closeEntry();
            }
        }
        System.out.println("remapped " + classes.size() + " classes, " + res.size() + " resources");
    }

    static String mcp(String srg) { String n = srgToMcp.get(srg); return n != null ? n : srg; }

    static final class R extends Remapper {
        @Override public String map(String name) {
            String m = notchClass.get(name);
            if (m != null) return m;
            int d = name.lastIndexOf('$');
            if (d > 0) {
                String outer = map(name.substring(0, d));
                if (!outer.equals(name.substring(0, d))) return outer + name.substring(d);
            }
            return name;
        }
        @Override public String mapFieldName(String owner, String name, String desc) {
            Deque<String> todo = new ArrayDeque<>();
            Set<String> seen = new HashSet<>();
            todo.add(owner);
            while (!todo.isEmpty()) {
                String o = todo.poll();
                if (o == null || !seen.add(o)) continue;
                String srg = notchField.get(o + "/" + name);
                if (srg != null) return mcp(srg);
                ClassNode cn = nodes.get(o);
                if (cn == null) continue;
                if (cn.superName != null) todo.add(cn.superName);
                todo.addAll(cn.interfaces);
            }
            return name;
        }
        @Override public String mapMethodName(String owner, String name, String desc) {
            if (name.startsWith("<")) return name;
            Deque<String> todo = new ArrayDeque<>();
            Set<String> seen = new HashSet<>();
            todo.add(owner);
            while (!todo.isEmpty()) {
                String o = todo.poll();
                if (o == null || !seen.add(o)) continue;
                String srg = notchMethod.get(o + "/" + name + " " + desc);
                if (srg != null) return mcp(srg);
                ClassNode cn = nodes.get(o);
                if (cn == null) continue;
                if (cn.superName != null) todo.add(cn.superName);
                todo.addAll(cn.interfaces);
            }
            return name;
        }
        @Override public String mapInvokeDynamicMethodName(String name, String desc) {
            String itf = Type.getReturnType(desc).getInternalName();
            Deque<String> todo = new ArrayDeque<>();
            Set<String> seen = new HashSet<>();
            todo.add(itf);
            while (!todo.isEmpty()) {
                String o = todo.poll();
                if (o == null || !seen.add(o)) continue;
                ClassNode cn = nodes.get(o);
                if (cn == null) continue;
                for (jdk.internal.org.objectweb.asm.tree.MethodNode m : cn.methods)
                    if (m.name.equals(name) && (m.access & 0x0400) != 0) {
                        String srg = notchMethod.get(o + "/" + name + " " + m.desc);
                        if (srg != null) return mcp(srg);
                    }
                todo.addAll(cn.interfaces);
            }
            return name;
        }
    }
}

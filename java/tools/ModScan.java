/* ModScan - what a Forge mod jar will reach in the shim that is not wired to the engine.
 *
 * It reads every class of a mod jar and every call its methods make (SRG names renamed back to MCP with tools/mcp),
 * resolves each call up the class hierarchy - the mod's own classes, then the shim's - to the class that declares the
 * method, and reports the ones whose body is a generated stub (it calls slopcraft.forge.Stub.hit, so a member that
 * java/tools/Transplant.java gave vanilla's body is not one). Calls into the shim's real or hand-written code are
 * followed too, --depth levels deep, so a stub the mod reaches through vanilla's own code (a path finder's
 * ChunkCache, an advancement's rewards) is reported with the chain that reaches it. A virtual call is taken as
 * resolved statically: an override it may land on at run time is not followed, so the result is a to-do list to
 * confirm by playing (the log's "unwired API reached" lines), not a proof.
 *
 *   java --add-exports java.base/jdk.internal.org.objectweb.asm=ALL-UNNAMED \
 *        --add-exports java.base/jdk.internal.org.objectweb.asm.tree=ALL-UNNAMED -cp build/java/tools ModScan \
 *        --mcp tools/mcp --shim build/java/genout --shim build/java/real-mcp --real build/java/override-srg
 *        [--depth 3] [--engine build/java/gen] mod.jar...
 *
 * --shim names the MCP-named class trees of the built shim (the engine's classes after Transplant, the real ones).
 * --real names the tree of real classes the jar takes in place of generated ones (an engine class's real nested
 * classes and enums, ShimGen's override-srg): such a class is read from the last --shim tree, the real one.
 * --engine names the generated source tree: the engine-owned classes the mod extends are listed as well. */

import jdk.internal.org.objectweb.asm.ClassReader;
import jdk.internal.org.objectweb.asm.Opcodes;
import jdk.internal.org.objectweb.asm.tree.AbstractInsnNode;
import jdk.internal.org.objectweb.asm.tree.ClassNode;
import jdk.internal.org.objectweb.asm.tree.MethodInsnNode;
import jdk.internal.org.objectweb.asm.tree.MethodNode;

import java.io.*;
import java.nio.file.*;
import java.util.*;
import java.util.zip.*;

public class ModScan {
    static final Map<String, String> srg = new HashMap<>();
    static final List<Path> shimDirs = new ArrayList<>();
    static Path realDir;
    static final Map<String, ClassNode> modClasses = new HashMap<>();
    static final Map<String, ClassNode> shimCache = new HashMap<>();

    public static void main(String[] args) throws IOException {
        String mcp = "tools/mcp", engine = null;
        int depth = 3;
        List<String> jars = new ArrayList<>();
        for (int i = 0; i < args.length; i++) {
            switch (args[i]) {
                case "--mcp": mcp = args[++i]; break;
                case "--shim": shimDirs.add(Paths.get(args[++i])); break;
                case "--real": realDir = Paths.get(args[++i]); break;
                case "--engine": engine = args[++i]; break;
                case "--depth": depth = Integer.parseInt(args[++i]); break;
                default: jars.add(args[i]);
            }
        }
        for (String f : new String[] {"methods.csv", "fields.csv"}) {
            for (String line : Files.readAllLines(Paths.get(mcp, f))) {
                String[] p = line.split(",", 3);
                if (p.length >= 2 && p[0].startsWith("f")) srg.put(p[0], p[1]);
            }
        }
        for (String jar : jars) {
            try (ZipFile z = new ZipFile(jar)) {
                for (Enumeration<? extends ZipEntry> en = z.entries(); en.hasMoreElements(); ) {
                    ZipEntry e = en.nextElement();
                    if (!e.getName().endsWith(".class")) continue;
                    ClassNode cn = new ClassNode();
                    try (InputStream in = z.getInputStream(e)) { new ClassReader(in).accept(cn, 0); }
                    catch (RuntimeException ex) { continue; }
                    modClasses.put(cn.name, cn);
                }
            }
        }
        Set<String> engineClasses = new HashSet<>();
        if (engine != null) {
            Path root = Paths.get(engine);
            try (java.util.stream.Stream<Path> s = Files.walk(root)) {
                s.filter(p -> p.toString().endsWith(".java")).forEach(p -> {
                    String rel = root.relativize(p).toString().replace('\\', '/');
                    engineClasses.add(rel.substring(0, rel.length() - 5));
                });
            }
        }
        Map<String, Integer> direct = new TreeMap<>(), supers = new TreeMap<>();
        Map<String, String> directFrom = new HashMap<>(), indirect = new TreeMap<>();
        Map<String, Integer> visited = new HashMap<>();
        Deque<Object[]> work = new ArrayDeque<>();
        for (ClassNode cn : modClasses.values()) {
            List<String> sup = new ArrayList<>();
            if (cn.superName != null) sup.add(cn.superName);
            sup.addAll(cn.interfaces);
            for (String s : sup) if (engineClasses.contains(top(s))) supers.merge(s.replace('/', '.'), 1, Integer::sum);
            for (MethodNode mn : cn.methods) {
                if (mn.instructions == null) continue;
                String from = cn.name + "." + srg.getOrDefault(mn.name, mn.name);
                for (AbstractInsnNode in : mn.instructions.toArray()) {
                    if (!(in instanceof MethodInsnNode)) continue;
                    MethodInsnNode mi = (MethodInsnNode) in;
                    String name = srg.getOrDefault(mi.name, mi.name);
                    String decl = resolve(mi.owner, name, mi.desc);
                    if (decl == null || modClasses.containsKey(decl)) continue;
                    String key = decl + "." + name + mi.desc;
                    if (isStub(decl, name, mi.desc)) {
                        direct.merge(key, 1, Integer::sum);
                        directFrom.putIfAbsent(key, from);
                    } else {
                        work.add(new Object[] {decl, name, mi.desc, 1, from + " -> " + key});
                    }
                }
            }
        }
        while (!work.isEmpty()) {
            Object[] w = work.poll();
            String owner = (String) w[0], name = (String) w[1], desc = (String) w[2], chain = (String) w[4];
            int d = (Integer) w[3];
            String k = owner + "." + name + desc;
            Integer seen = visited.get(k);
            if (seen != null && seen <= d) continue;
            visited.put(k, d);
            if (d > depth) continue;
            ClassNode cn = shim(owner);
            if (cn == null) continue;
            for (MethodNode mn : cn.methods) {
                if (!mn.name.equals(name) || !mn.desc.equals(desc) || mn.instructions == null) continue;
                for (AbstractInsnNode in : mn.instructions.toArray()) {
                    if (!(in instanceof MethodInsnNode)) continue;
                    MethodInsnNode mi = (MethodInsnNode) in;
                    if (mi.owner.startsWith("slopcraft/") || mi.owner.startsWith("java/")) continue;
                    String decl = resolve(mi.owner, mi.name, mi.desc);
                    if (decl == null || modClasses.containsKey(decl)) continue;
                    String key = decl + "." + mi.name + mi.desc;
                    if (isStub(decl, mi.name, mi.desc)) {
                        if (!direct.containsKey(key)) indirect.putIfAbsent(key, chain + " -> " + key);
                    } else work.add(new Object[] {decl, mi.name, mi.desc, d + 1, chain + " -> " + key});
                }
            }
        }
        System.out.printf("%d mod classes; %d stubs called directly, %d more reached through the shim's code; %d engine-owned supertypes%n",
                          modClasses.size(), direct.size(), indirect.size(), supers.size());
        System.out.println();
        System.out.println("== engine-owned classes the mod extends or implements (count of mod classes)");
        supers.entrySet().stream().sorted((a, b) -> b.getValue() - a.getValue())
              .forEach(e -> System.out.printf("%5d  %s%n", e.getValue(), e.getKey()));
        System.out.println();
        System.out.println("== stubs the mod calls (call sites, first caller)");
        direct.entrySet().stream().sorted((a, b) -> b.getValue() - a.getValue())
              .forEach(e -> System.out.printf("%5d  %s   [%s]%n", e.getValue(), e.getKey().replace('/', '.'), directFrom.get(e.getKey())));
        System.out.println();
        System.out.println("== stubs reached through the shim's own code (one chain each)");
        for (Map.Entry<String, String> e : indirect.entrySet())
            System.out.println("  " + e.getKey().replace('/', '.') + "\n        via " + e.getValue());
    }

    static ClassNode shim(String name) {
        if (shimCache.containsKey(name)) return shimCache.get(name);
        ClassNode cn = null;
        boolean real = realDir != null && !shimDirs.isEmpty() && Files.isRegularFile(realDir.resolve(name + ".class"));
        for (Path d : real ? shimDirs.subList(shimDirs.size() - 1, shimDirs.size()) : shimDirs) {
            Path p = d.resolve(name + ".class");
            if (!Files.isRegularFile(p)) continue;
            cn = new ClassNode();
            try { new ClassReader(Files.readAllBytes(p)).accept(cn, 0); } catch (IOException e) { cn = null; }
            break;
        }
        shimCache.put(name, cn);
        return cn;
    }

    /** the class that declares owner.name+desc: the superclasses first, then the interfaces (a default method) */
    static String resolve(String owner, String name, String desc) {
        Deque<String> q = new ArrayDeque<>();
        q.add(owner);
        Set<String> seen = new HashSet<>();
        String abstractIn = null;
        while (!q.isEmpty()) {
            String c = q.poll();
            if (!seen.add(c)) continue;
            ClassNode cn = modClasses.containsKey(c) ? modClasses.get(c) : shim(c);
            if (cn == null) continue;
            for (MethodNode mn : cn.methods) {
                String mname = modClasses.containsKey(c) ? srg.getOrDefault(mn.name, mn.name) : mn.name;
                if (!mname.equals(name) || !mn.desc.equals(desc)) continue;
                if ((mn.access & Opcodes.ACC_ABSTRACT) != 0) { if (abstractIn == null) abstractIn = c; continue; }
                return c;
            }
            if (cn.superName != null) q.add(cn.superName);
            q.addAll(cn.interfaces);
        }
        return abstractIn;
    }

    /** a generated stub: its body starts by calling Stub.hit */
    static boolean isStub(String owner, String name, String desc) {
        ClassNode cn = shim(owner);
        if (cn == null) return false;
        for (MethodNode mn : cn.methods) {
            if (!mn.name.equals(name) || !mn.desc.equals(desc) || mn.instructions == null) continue;
            int n = 0;
            for (AbstractInsnNode in : mn.instructions.toArray()) {
                if (in instanceof MethodInsnNode && ((MethodInsnNode) in).owner.equals("slopcraft/forge/Stub")
                    && ((MethodInsnNode) in).name.equals("hit")) return true;
                if (in.getOpcode() >= 0 && ++n > 6) break;
            }
        }
        return false;
    }

    static String top(String internal) {
        int d = internal.indexOf('$');
        return d > 0 ? internal.substring(0, d) : internal;
    }
}

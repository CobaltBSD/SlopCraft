/* ModScan - what a Forge mod jar will reach in the shim that is not wired to the engine.
 *
 * It reads every class of a mod jar, collects the methods it calls (MethodInsn, invokedynamic handles aside) and
 * the classes it extends, renames SRG names back to MCP with tools/mcp, and reports the ones the full shim has
 * only as stubs (build/java/gen/slopcraft/forge/stubs.txt, written by ShimGen): which stub is called, from how many
 * places, and which engine-owned classes the mod subclasses. That is the to-do list for making the mod run, in
 * the order the mod needs it, before running it at all.
 *
 *   java -cp build/java/tools ModScan --mcp tools/mcp --stubs build/java/gen/slopcraft/forge/stubs.txt \
 *        --engine build/java/gen [--top 200] mod.jar...
 *
 * --engine names the generated source tree: a class there is engine-owned (the rest of the surface is real). */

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
    public static void main(String[] args) throws IOException {
        String mcp = "tools/mcp", stubsPath = null, engine = null;
        int top = 200;
        List<String> jars = new ArrayList<>();
        for (int i = 0; i < args.length; i++) {
            switch (args[i]) {
                case "--mcp": mcp = args[++i]; break;
                case "--stubs": stubsPath = args[++i]; break;
                case "--engine": engine = args[++i]; break;
                case "--top": top = Integer.parseInt(args[++i]); break;
                default: jars.add(args[i]);
            }
        }
        Map<String, String> srg = new HashMap<>();
        for (String f : new String[] {"methods.csv", "fields.csv"}) {
            for (String line : Files.readAllLines(Paths.get(mcp, f))) {
                String[] p = line.split(",", 3);
                if (p.length >= 2 && p[0].startsWith("f")) srg.put(p[0], p[1]);
            }
        }
        Set<String> stubs = new HashSet<>();
        if (stubsPath != null) for (String l : Files.readAllLines(Paths.get(stubsPath))) stubs.add(l.trim());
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
        Map<String, Integer> calls = new TreeMap<>(), supers = new TreeMap<>(), engineUse = new TreeMap<>();
        int classes = 0;
        for (String jar : jars) {
            try (ZipFile z = new ZipFile(jar)) {
                for (Enumeration<? extends ZipEntry> en = z.entries(); en.hasMoreElements(); ) {
                    ZipEntry e = en.nextElement();
                    if (!e.getName().endsWith(".class")) continue;
                    ClassNode cn = new ClassNode();
                    try (InputStream in = z.getInputStream(e)) { new ClassReader(in).accept(cn, 0); }
                    catch (RuntimeException ex) { continue; }
                    classes++;
                    List<String> sup = new ArrayList<>();
                    if (cn.superName != null) sup.add(cn.superName);
                    sup.addAll(cn.interfaces);
                    for (String s : sup) if (engineClasses.contains(top(s))) supers.merge(s.replace('/', '.'), 1, Integer::sum);
                    for (MethodNode mn : cn.methods) {
                        if (mn.instructions == null) continue;
                        for (AbstractInsnNode in : mn.instructions.toArray()) {
                            if (!(in instanceof MethodInsnNode)) continue;
                            MethodInsnNode mi = (MethodInsnNode) in;
                            if (!mi.owner.startsWith("net/minecraft")) continue;
                            String name = srg.getOrDefault(mi.name, mi.name);
                            String key = mi.owner.replace('/', '.') + "." + name + mi.desc;
                            if (stubs.contains(key)) calls.merge(key, 1, Integer::sum);
                            if (engineClasses.contains(top(mi.owner))) engineUse.merge(mi.owner.replace('/', '.'), 1, Integer::sum);
                        }
                    }
                }
            }
        }
        System.out.printf("%d classes scanned; %d distinct stub members called; %d engine-owned supertypes%n",
                          classes, calls.size(), supers.size());
        System.out.println();
        System.out.println("== engine-owned classes the mod extends or implements (count of mod classes)");
        supers.entrySet().stream().sorted((a, b) -> b.getValue() - a.getValue())
              .forEach(e -> System.out.printf("%5d  %s%n", e.getValue(), e.getKey()));
        System.out.println();
        System.out.println("== stub members called (call sites)");
        calls.entrySet().stream().sorted((a, b) -> b.getValue() - a.getValue()).limit(top)
             .forEach(e -> System.out.printf("%5d  %s%n", e.getValue(), e.getKey()));
        System.out.println();
        System.out.println("== engine-owned classes called into (call sites, wired or not)");
        engineUse.entrySet().stream().sorted((a, b) -> b.getValue() - a.getValue()).limit(top)
                 .forEach(e -> System.out.printf("%5d  %s%n", e.getValue(), e.getKey()));
    }

    static String top(String internal) {
        int d = internal.indexOf('$');
        return d > 0 ? internal.substring(0, d) : internal;
    }
}

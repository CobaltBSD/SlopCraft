/* Transplant - gives the engine's generated classes vanilla's own bodies where ShimGen left them only a stub.
 *
 * ShimGen generates the engine's classes (Entity, EntityLivingBase, EntityLiving, ...) as source: the members the
 * layer wires to the engine are written by hand in java/full, the rest are stubs that do nothing. For a class whose
 * objects the layer also SIMULATES - an entity of a Forge mod's own class runs its vanilla superclasses' code as it
 * would in Forge (slopcraft.forge.Sim) - a stub is not good enough: a mod's mob calls getNavigator(), faceEntity(),
 * attackEntityAsMob() and a hundred more, and each has to be vanilla's. So after javac, this tool puts the real
 * method body into every stub of the classes it is given (build/java/gen-members.txt lists which methods are
 * generated; build/java/engine-real-mcp holds vanilla's bytecode of the engine's classes under MCP names), and with
 * it whatever private members and anonymous classes those bodies use. Hand-written members are never touched, nor
 * constructors and static initializers: those stay the layer's. Runs on the MCP-named classes, before Reobf.
 *
 *   java Transplant --gen DIR --real DIR --members FILE --classes FILE [--deny FILE] [--report FILE]
 *
 * --classes: one entry per line, a class (net/minecraft/entity/Entity) or a package prefix ending in '/'.
 *         "stubs <class>" is the same here; to ShimGen it says the class is not given vanilla's overrides of its
 *         hand-written superclasses' members (a view the engine runs, such as a boat: only its stubs change).
 *         "stubs <class> name name ..." transplants only the methods of those names.
 * --deny: "owner name+desc" or "owner name" per line: methods that keep their stub (or their hand-written body).
 *         "inherit owner name" instead: the generated method only calls its superclass's - where vanilla's override
 *         is about the vanilla object's own machinery (EntityPlayerMP.sendMessage and its connection) and the
 *         layer's hand-written member above it is the one that does the job over the engine.
 * The report says, per class, what was transplanted, which private members came along, which static fields a body
 * uses that nothing initialises (the hand-written class must declare those), and which of the engine's stubs a
 * transplanted body still calls. */

import jdk.internal.org.objectweb.asm.ClassReader;
import jdk.internal.org.objectweb.asm.ClassWriter;
import jdk.internal.org.objectweb.asm.Handle;
import jdk.internal.org.objectweb.asm.Opcodes;
import jdk.internal.org.objectweb.asm.Type;
import jdk.internal.org.objectweb.asm.tree.*;

import java.io.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.util.*;

public class Transplant {
    static Path genDir, realDir;
    static final Map<String, Set<String>> generated = new HashMap<>();   // owner -> name+desc
    static final List<String> classPatterns = new ArrayList<>();
    static final Set<String> deny = new HashSet<>();
    /* "stubs <class> name ...": the methods of that class that are transplanted (any other keeps its stub) */
    static final Map<String, Set<String>> ONLY = new HashMap<>();
    static final Set<String> inherit = new HashSet<>();
    static final StringBuilder report = new StringBuilder();
    static int transplanted, addedMethods, addedFields, copiedClasses;

    public static void main(String[] args) throws Exception {
        String members = null, classes = null, denyFile = null, reportFile = null;
        for (int i = 0; i < args.length; i++) {
            switch (args[i]) {
                case "--gen": genDir = Paths.get(args[++i]); break;
                case "--real": realDir = Paths.get(args[++i]); break;
                case "--members": members = args[++i]; break;
                case "--classes": classes = args[++i]; break;
                case "--deny": denyFile = args[++i]; break;
                case "--report": reportFile = args[++i]; break;
                default: throw new IllegalArgumentException("unknown option " + args[i]);
            }
        }
        if (genDir == null || realDir == null || members == null || classes == null) {
            System.err.println("usage: Transplant --gen DIR --real DIR --members FILE --classes FILE [--deny FILE] [--report FILE]");
            System.exit(2);
        }
        for (String l : Files.readAllLines(Paths.get(members), StandardCharsets.UTF_8)) {
            int sp = l.indexOf(' ');
            if (sp > 0) generated.computeIfAbsent(l.substring(0, sp), k -> new HashSet<>()).add(l.substring(sp + 1).trim());
        }
        for (String l : Files.readAllLines(Paths.get(classes), StandardCharsets.UTF_8)) {
            l = l.trim();
            if (l.startsWith("stubs ")) {
                String[] w = l.substring(6).trim().split("\\s+");
                l = w[0];
                // "stubs <class> name name ...": only those methods of it
                if (w.length > 1) ONLY.computeIfAbsent(l, k -> new HashSet<>()).addAll(Arrays.asList(w).subList(1, w.length));
            }
            if (!l.isEmpty() && !l.startsWith("#")) classPatterns.add(l);
        }
        if (denyFile != null)
            for (String l : Files.readAllLines(Paths.get(denyFile), StandardCharsets.UTF_8)) {
                l = l.trim();
                if (l.startsWith("inherit ")) inherit.add(l.substring(8).trim());
                else if (!l.isEmpty() && !l.startsWith("#")) deny.add(l);
            }
        List<Path> files = new ArrayList<>();
        try (java.util.stream.Stream<Path> s = Files.walk(genDir)) { s.filter(p -> p.toString().endsWith(".class")).forEach(files::add); }
        Collections.sort(files);
        for (Path p : files) {
            String name = genDir.relativize(p).toString().replace('\\', '/');
            name = name.substring(0, name.length() - ".class".length());
            if (!matches(name)) continue;
            Path rp = realDir.resolve(name + ".class");
            if (!Files.isRegularFile(rp)) continue;
            process(name, p, rp);
        }
        String summary = String.format("Transplant: %d method bodies, %d private methods and %d fields added, %d classes copied",
                                       transplanted, addedMethods, addedFields, copiedClasses);
        System.out.println(summary);
        if (reportFile != null) Files.write(Paths.get(reportFile), (summary + "\n" + report).getBytes(StandardCharsets.UTF_8));
    }

    static boolean matches(String name) {
        String top = name.indexOf('$') > 0 ? name.substring(0, name.indexOf('$')) : name;
        for (String p : classPatterns) if (p.endsWith("/") ? top.startsWith(p) : top.equals(p) || name.equals(p)) return true;
        return false;
    }

    static ClassNode read(Path p) throws IOException {
        ClassNode cn = new ClassNode();
        new ClassReader(Files.readAllBytes(p)).accept(cn, 0);
        return cn;
    }

    static void write(ClassNode cn, Path p) throws IOException {
        ClassWriter cw = new ClassWriter(0);
        cn.accept(cw);
        Files.write(p, cw.toByteArray());
    }

    static final class Job {
        final ClassNode comp, real;
        final Map<String, MethodNode> realMethods = new HashMap<>();
        final Map<String, FieldNode> realFields = new HashMap<>();
        final Set<String> compMethods = new HashSet<>();
        final Map<String, FieldNode> compFields = new HashMap<>();
        final Deque<MethodNode> work = new ArrayDeque<>();
        final StringBuilder log = new StringBuilder();
        final Set<String> stubCalls = new TreeSet<>();
        final Set<String> missing = new HashSet<>();
        /* static fields the compiled class's own initializer leaves null or a stub's zero (a generated field): a
         * transplanted body reading one reads nothing, so the hand-written class has to declare it */
        final Set<String> nullStatics = new HashSet<>();
        final Set<String> nullStaticsSeen = new HashSet<>();
        /* the transplanted methods whose bodies name a field the compiled class has with another type: they keep
         * their stub (and are reported), since their vanilla body could not link */
        final Set<MethodNode> broken = new HashSet<>();
        MethodNode current;

        Job(ClassNode comp, ClassNode real) {
            this.comp = comp;
            this.real = real;
            for (MethodNode m : real.methods) realMethods.put(m.name + m.desc, m);
            for (FieldNode f : real.fields) realFields.put(f.name, f);
            for (MethodNode m : comp.methods) compMethods.add(m.name + m.desc);
            for (FieldNode f : comp.fields) compFields.put(f.name, f);
            for (MethodNode m : comp.methods) {
                if (!m.name.equals("<clinit>")) continue;
                AbstractInsnNode prev = null;
                for (AbstractInsnNode in = m.instructions.getFirst(); in != null; in = in.getNext()) {
                    if (in.getOpcode() < 0) continue;
                    if (in.getOpcode() == Opcodes.PUTSTATIC && ((FieldInsnNode) in).owner.equals(comp.name) && prev != null
                        && (prev.getOpcode() == Opcodes.ACONST_NULL || (prev instanceof MethodInsnNode && ((MethodInsnNode) prev).owner.equals("slopcraft/forge/Stub"))))
                        nullStatics.add(((FieldInsnNode) in).name);
                    prev = in;
                }
            }
        }
    }

    /** the method's body becomes "return super.m(args)" */
    static void superCall(MethodNode m, String superName) {
        InsnList l = new InsnList();
        l.add(new VarInsnNode(Opcodes.ALOAD, 0));
        int slot = 1;
        for (Type t : Type.getArgumentTypes(m.desc)) {
            l.add(new VarInsnNode(t.getOpcode(Opcodes.ILOAD), slot));
            slot += t.getSize();
        }
        l.add(new MethodInsnNode(Opcodes.INVOKESPECIAL, superName, m.name, m.desc, false));
        l.add(new InsnNode(Type.getReturnType(m.desc).getOpcode(Opcodes.IRETURN)));
        m.instructions = l;
        m.tryCatchBlocks = new ArrayList<>();
        m.localVariables = null;
        m.maxStack = slot + 2;
        m.maxLocals = slot;
    }

    static void process(String name, Path compPath, Path realPath) throws IOException {
        Job j = new Job(read(compPath), read(realPath));
        Set<String> gen = generated.getOrDefault(name, Collections.emptySet());
        int inherited = 0;
        List<String> done = new ArrayList<>();
        Map<MethodNode, Object[]> stubs = new HashMap<>();
        for (MethodNode cm : j.comp.methods) {
            String key = cm.name + cm.desc;
            // a hand-written sc_vanilla_X is where the wiring keeps vanilla's X to fall back to
            boolean renamed = cm.name.startsWith("sc_vanilla_");
            String realKey = renamed ? cm.name.substring("sc_vanilla_".length()) + cm.desc : key;
            if (cm.name.startsWith("<") || (!renamed && !gen.contains(key))) continue;
            if (!renamed && (inherit.contains(name + " " + key) || inherit.contains(name + " " + cm.name))
                && (cm.access & (Opcodes.ACC_STATIC | Opcodes.ACC_ABSTRACT)) == 0) {
                superCall(cm, j.comp.superName);
                inherited++;
                j.log.append("  INHERIT ").append(key).append('\n');
                continue;
            }
            if (!renamed && (deny.contains(name + " " + key) || deny.contains(name + " " + cm.name))) continue;
            if (!renamed && ONLY.containsKey(name) && !ONLY.get(name).contains(cm.name)) continue;
            MethodNode rm = j.realMethods.get(realKey);
            if (renamed && rm == null) { j.log.append("  NO-VANILLA ").append(key).append('\n'); continue; }
            if (rm == null || (rm.access & (Opcodes.ACC_ABSTRACT | Opcodes.ACC_NATIVE)) != 0) continue;
            if ((cm.access & Opcodes.ACC_ABSTRACT) != 0) continue;
            stubs.put(cm, new Object[] {cm.instructions, cm.tryCatchBlocks, cm.localVariables, cm.maxStack, cm.maxLocals});
            cm.instructions = rm.instructions;
            cm.tryCatchBlocks = rm.tryCatchBlocks;
            cm.localVariables = rm.localVariables;
            cm.maxStack = rm.maxStack;
            cm.maxLocals = rm.maxLocals;
            cm.visibleLocalVariableAnnotations = null;
            cm.invisibleLocalVariableAnnotations = null;
            cm.visibleTypeAnnotations = null;
            cm.invisibleTypeAnnotations = null;
            j.work.add(cm);
            done.add(cm.name + cm.desc);
            transplanted++;
        }
        if (done.isEmpty() && inherited == 0) return;
        drain(j, name);
        // a body that could not link goes back to its stub
        for (MethodNode cm : j.broken) {
            Object[] o = stubs.get(cm);
            if (o == null) continue;
            cm.instructions = (InsnList) o[0];
            @SuppressWarnings("unchecked") List<TryCatchBlockNode> tc = (List<TryCatchBlockNode>) o[1];
            cm.tryCatchBlocks = tc;
            @SuppressWarnings("unchecked") List<LocalVariableNode> lv = (List<LocalVariableNode>) o[2];
            cm.localVariables = lv;
            cm.maxStack = (Integer) o[3];
            cm.maxLocals = (Integer) o[4];
            done.remove(cm.name + cm.desc);
            transplanted--;
            j.log.append("  REVERTED ").append(cm.name).append(cm.desc).append('\n');
        }
        write(j.comp, compPath);
        report.append("\n== ").append(name).append(" (").append(done.size()).append(" bodies)\n");
        for (String d : done) report.append("  real ").append(d).append('\n');
        report.append(j.log);
        for (String s : j.stubCalls) report.append("  calls-stub ").append(s).append('\n');
    }

    /* Every member of the class a transplanted body names that the compiled class does not have: vanilla's own
     * (private) methods, which come along with their bodies, and fields; the class's anonymous and synthetic nested
     * classes are copied whole the first time a body names them. */
    static void drain(Job j, String owner) throws IOException {
        while (!j.work.isEmpty()) {
            MethodNode m = j.work.poll();
            j.current = m;
            for (AbstractInsnNode in = m.instructions.getFirst(); in != null; in = in.getNext()) {
                if (in instanceof FieldInsnNode) {
                    FieldInsnNode f = (FieldInsnNode) in;
                    if (f.owner.equals(owner)) needField(j, f.name, f.desc, f.getOpcode() == Opcodes.GETSTATIC || f.getOpcode() == Opcodes.PUTSTATIC);
                    else nested(j, f.owner, owner);
                } else if (in instanceof MethodInsnNode) {
                    MethodInsnNode mi = (MethodInsnNode) in;
                    if (mi.owner.equals(owner)) needMethod(j, mi.name, mi.desc);
                    else {
                        nested(j, mi.owner, owner);
                        Set<String> g = generated.get(mi.owner);
                        if (g != null && g.contains(mi.name + mi.desc) && !matches(mi.owner)) j.stubCalls.add(mi.owner + "." + mi.name + mi.desc);
                    }
                } else if (in instanceof InvokeDynamicInsnNode) {
                    for (Object a : ((InvokeDynamicInsnNode) in).bsmArgs)
                        if (a instanceof Handle && ((Handle) a).getOwner().equals(owner)) needMethod(j, ((Handle) a).getName(), ((Handle) a).getDesc());
                } else if (in instanceof TypeInsnNode) {
                    nested(j, ((TypeInsnNode) in).desc, owner);
                } else if (in instanceof LdcInsnNode && ((LdcInsnNode) in).cst instanceof Type) {
                    Type t = (Type) ((LdcInsnNode) in).cst;
                    if (t.getSort() == Type.OBJECT) nested(j, t.getInternalName(), owner);
                }
            }
        }
    }

    static void needField(Job j, String name, String desc, boolean isStatic) {
        FieldNode have = j.compFields.get(name);
        if (have != null) {
            if (!have.desc.equals(desc)) {
                j.log.append("  CONFLICT field ").append(name).append(" is ").append(have.desc).append(", vanilla's ").append(desc).append('\n');
                if (j.current != null) j.broken.add(j.current);
            } else if (isStatic && j.nullStatics.contains(name) && j.nullStaticsSeen.add(name)) {
                j.log.append("  NULL-STATIC ").append(name).append(' ').append(desc).append('\n');
            }
            return;
        }
        FieldNode rf = j.realFields.get(name);
        if (rf == null) return;                      // inherited
        FieldNode nf = new FieldNode(rf.access, rf.name, rf.desc, rf.signature, rf.value);
        j.comp.fields.add(nf);
        j.compFields.put(name, nf);
        addedFields++;
        boolean st = (rf.access & Opcodes.ACC_STATIC) != 0;
        if (st && rf.value == null) {
            // a final static with no initialiser would be null for ever: take the final off, and say so
            nf.access &= ~Opcodes.ACC_FINAL;
            j.log.append("  UNINIT-STATIC ").append(name).append(' ').append(desc).append('\n');
        } else {
            if (!st) nf.access &= ~Opcodes.ACC_FINAL;   // no constructor of ours assigns it
            j.log.append("  field ").append(st ? "static " : "").append(name).append(' ').append(desc).append('\n');
        }
    }

    static void needMethod(Job j, String name, String desc) {
        String key = name + desc;
        if (j.compMethods.contains(key)) return;
        MethodNode rm = j.realMethods.get(key);
        if (rm == null) return;                      // inherited
        if (name.equals("<init>")) { j.log.append("  CONSTRUCTOR-NEEDED ").append(key).append('\n'); return; }
        // only what nobody else could declare comes along: vanilla's private and synthetic methods. A public one
        // the compiled class lacks is an override ShimGen left to a hand-written superclass - that one stands.
        if ((rm.access & (Opcodes.ACC_PRIVATE | Opcodes.ACC_SYNTHETIC)) == 0) {
            if (j.missing.add(key)) j.log.append("  MISSING-OVERRIDE ").append(key).append('\n');
            return;
        }
        j.comp.methods.add(rm);
        j.compMethods.add(key);
        j.work.add(rm);
        addedMethods++;
        j.log.append("  method ").append(key).append('\n');
    }

    /* an anonymous or synthetic nested class of the owner (Entity$1, EntityLiving$2) that the compiled output does
     * not have: copied from vanilla, and what it names of its outer class is added like the bodies' own needs */
    static final Set<String> copied = new HashSet<>();

    static void nested(Job j, String cls, String owner) throws IOException {
        if (cls.startsWith("[")) {
            Type t = Type.getType(cls);
            while (t.getSort() == Type.ARRAY) t = t.getElementType();
            if (t.getSort() != Type.OBJECT) return;
            cls = t.getInternalName();
        }
        if (!cls.startsWith(owner + "$") || copied.contains(cls)) return;
        Path dst = genDir.resolve(cls + ".class");
        if (Files.isRegularFile(dst)) return;
        Path src = realDir.resolve(cls + ".class");
        if (!Files.isRegularFile(src)) { j.log.append("  MISSING nested ").append(cls).append('\n'); return; }
        copied.add(cls);
        ClassNode nc = read(src);
        Files.createDirectories(dst.getParent());
        write(nc, dst);
        copiedClasses++;
        j.log.append("  class ").append(cls).append('\n');
        // what it reaches in the outer class (the access$ methods, the outer's privates)
        for (MethodNode m : nc.methods) {
            for (AbstractInsnNode in = m.instructions.getFirst(); in != null; in = in.getNext()) {
                if (in instanceof FieldInsnNode && ((FieldInsnNode) in).owner.equals(owner)) {
                    FieldInsnNode f = (FieldInsnNode) in;
                    needField(j, f.name, f.desc, f.getOpcode() == Opcodes.GETSTATIC || f.getOpcode() == Opcodes.PUTSTATIC);
                } else if (in instanceof MethodInsnNode && ((MethodInsnNode) in).owner.equals(owner)) {
                    needMethod(j, ((MethodInsnNode) in).name, ((MethodInsnNode) in).desc);
                } else if (in instanceof TypeInsnNode) {
                    nested(j, ((TypeInsnNode) in).desc, owner);
                }
            }
        }
    }
}

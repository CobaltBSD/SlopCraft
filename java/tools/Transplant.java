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
        // every engine class: vanilla's private fields it does not have (ShimGen generates what a mod can link
        // against, and a private field is not that) - a mod reaches them by name through reflection
        // (ObfuscationReflectionHelper, ReflectionHelper.findField), often from a static initializer, where a
        // NoSuchFieldException breaks the whole class. The field is there, holding its default.
        int privateFields = 0, privateMethods = 0;
        for (Path p : files) {
            String name = genDir.relativize(p).toString().replace('\\', '/');
            name = name.substring(0, name.length() - ".class".length());
            Path rp = realDir.resolve(name + ".class");
            if (!Files.isRegularFile(rp)) continue;
            ClassNode comp = read(p), real = read(rp);
            Set<String> have = new HashSet<>();
            for (FieldNode f : comp.fields) have.add(f.name);
            int added = 0;
            for (FieldNode rf : real.fields) {
                if ((rf.access & Opcodes.ACC_PRIVATE) == 0 || (rf.access & Opcodes.ACC_SYNTHETIC) != 0 || have.contains(rf.name)) continue;
                FieldNode nf = new FieldNode(rf.access, rf.name, rf.desc, rf.signature, rf.value);
                // nothing of ours assigns it: a final would stay its default only by accident of the verifier -
                // except vanilla's LOGGER, which is always LogManager.getLogger() and is given that
                if ((rf.access & Opcodes.ACC_STATIC) != 0 && rf.value == null && rf.desc.equals(LOGGER)) initLogger(comp, rf.name);
                else if (rf.value == null) nf.access &= ~Opcodes.ACC_FINAL;
                comp.fields.add(nf);
                added++;
            }
            // and vanilla's private methods, as neutral bodies: what a mod's Mixin @Shadows or @Injects into in one of
            // these classes is there (the engine never calls it, so the mixin applies and changes nothing), where a
            // missing target fails the whole mixin and, with it, every other change it makes to the class
            Set<String> haveM = new HashSet<>();
            for (MethodNode m : comp.methods) haveM.add(m.name + m.desc);
            for (MethodNode rm : real.methods) {
                if ((rm.access & Opcodes.ACC_PRIVATE) == 0 || (rm.access & (Opcodes.ACC_SYNTHETIC | Opcodes.ACC_ABSTRACT | Opcodes.ACC_NATIVE)) != 0
                    || rm.name.startsWith("<") || haveM.contains(rm.name + rm.desc)) continue;
                MethodNode nm = new MethodNode(rm.access, rm.name, rm.desc, rm.signature, rm.exceptions.toArray(new String[0]));
                Type rt = Type.getReturnType(rm.desc);
                InsnList l = new InsnList();
                switch (rt.getSort()) {
                    case Type.VOID: break;
                    case Type.LONG: l.add(new InsnNode(Opcodes.LCONST_0)); break;
                    case Type.FLOAT: l.add(new InsnNode(Opcodes.FCONST_0)); break;
                    case Type.DOUBLE: l.add(new InsnNode(Opcodes.DCONST_0)); break;
                    case Type.OBJECT: case Type.ARRAY: l.add(new InsnNode(Opcodes.ACONST_NULL)); break;
                    default: l.add(new InsnNode(Opcodes.ICONST_0)); break;
                }
                l.add(new InsnNode(rt.getOpcode(Opcodes.IRETURN)));
                nm.instructions = l;
                int locals = (rm.access & Opcodes.ACC_STATIC) != 0 ? 0 : 1;
                for (Type t : Type.getArgumentTypes(rm.desc)) locals += t.getSize();
                nm.maxLocals = locals;
                nm.maxStack = 2;
                comp.methods.add(nm);
                added++;
                privateMethods++;
            }
            // and the compiler's accessors of them (access$000), with vanilla's bodies: a nested class that runs as
            // vanilla's bytecode inside an engine class (EntityVillager$PriceInfo) reaches its outer class's private
            // members through them
            for (MethodNode rm : real.methods) {
                if ((rm.access & Opcodes.ACC_SYNTHETIC) == 0 || (rm.access & Opcodes.ACC_STATIC) == 0 || !rm.name.startsWith("access$")
                    || haveM.contains(rm.name + rm.desc)) continue;
                comp.methods.add(rm);
                haveM.add(rm.name + rm.desc);
                added++;
                privateMethods++;
            }
            // vanilla's fields in vanilla's order, the layer's own after them: a mod reaches a private field by its
            // index too (ReflectionHelper.getPrivateValue(GuiScreen.class, gui, 7), the Aether's buttonList)
            Map<String, Integer> order = new HashMap<>();
            for (int k = 0; k < real.fields.size(); k++) order.put(real.fields.get(k).name, k);
            List<FieldNode> sorted = new ArrayList<>(comp.fields);
            sorted.sort(Comparator.comparingInt(fn -> order.getOrDefault(fn.name, Integer.MAX_VALUE)));
            boolean moved = !sorted.equals(comp.fields);
            if (moved) { comp.fields.clear(); comp.fields.addAll(sorted); }
            if (added == 0 && !moved) continue;
            write(comp, p);
            privateFields += added;
        }
        String summary = String.format("Transplant: %d method bodies, %d private methods and %d fields added, %d classes copied; "
                                       + "%d private members added for reflection and mixins (%d of them methods)",
                                       transplanted, addedMethods, addedFields, copiedClasses, privateFields, privateMethods);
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
        /* vanilla's anonymous classes a body names whose names the compiled class's own anonymous classes have
         * (EntityPlayer$1 is a data walker in vanilla, something else in the hand-written class): copied under
         * names of their own (EntityPlayer$sc_1), and the vanilla bodies that name them renamed to match */
        final Map<String, String> renamed = new HashMap<>();
        final List<MethodNode> bodies = new ArrayList<>();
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
        if (!j.renamed.isEmpty()) for (MethodNode m : j.bodies) rename(m, j.renamed);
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
            j.bodies.add(m);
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
        if (st && rf.value == null && desc.equals(LOGGER)) {
            initLogger(j.comp, name);
            j.log.append("  field static ").append(name).append(' ').append(desc).append(" (LogManager.getLogger())\n");
        } else if (st && rf.value == null) {
            // a final static with no initialiser would be null for ever: take the final off, and say so
            nf.access &= ~Opcodes.ACC_FINAL;
            j.log.append("  UNINIT-STATIC ").append(name).append(' ').append(desc).append('\n');
        } else {
            if (!st) nf.access &= ~Opcodes.ACC_FINAL;   // no constructor of ours assigns it
            j.log.append("  field ").append(st ? "static " : "").append(name).append(' ').append(desc).append('\n');
        }
    }

    static final String LOGGER = "Lorg/apache/logging/log4j/Logger;";

    /** vanilla's LOGGER = LogManager.getLogger(): the one static whose initialiser is always that, so a copied one is
     *  given it (in the compiled class's static initializer, made if it has none) */
    static void initLogger(ClassNode comp, String name) {
        MethodNode ci = null;
        for (MethodNode m : comp.methods) if (m.name.equals("<clinit>")) ci = m;
        if (ci == null) {
            ci = new MethodNode(Opcodes.ACC_STATIC, "<clinit>", "()V", null, null);
            ci.instructions.add(new InsnNode(Opcodes.RETURN));
            ci.maxStack = 1;
            comp.methods.add(ci);
        }
        InsnList init = new InsnList();
        init.add(new MethodInsnNode(Opcodes.INVOKESTATIC, "org/apache/logging/log4j/LogManager", "getLogger", "()Lorg/apache/logging/log4j/Logger;", false));
        init.add(new FieldInsnNode(Opcodes.PUTSTATIC, comp.name, name, LOGGER));
        ci.instructions.insert(init);
        ci.maxStack = Math.max(ci.maxStack, 1);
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

    /** the same class: its super class, interfaces and members' names and types */
    static boolean sameShape(ClassNode a, ClassNode b) {
        if (!Objects.equals(a.superName, b.superName) || !a.interfaces.equals(b.interfaces)) return false;
        Set<String> ma = new HashSet<>(), mb = new HashSet<>();
        for (MethodNode m : a.methods) ma.add(m.name + m.desc);
        for (MethodNode m : b.methods) mb.add(m.name + m.desc);
        for (FieldNode f : a.fields) ma.add(f.name + ":" + f.desc);
        for (FieldNode f : b.fields) mb.add(f.name + ":" + f.desc);
        return ma.equals(mb);
    }

    /** a body's references to classes copied under other names (Job.renamed), renamed */
    static void rename(MethodNode m, Map<String, String> names) {
        jdk.internal.org.objectweb.asm.commons.SimpleRemapper r = new jdk.internal.org.objectweb.asm.commons.SimpleRemapper(names);
        for (AbstractInsnNode in = m.instructions.getFirst(); in != null; in = in.getNext()) {
            if (in instanceof TypeInsnNode) ((TypeInsnNode) in).desc = r.mapType(((TypeInsnNode) in).desc);
            else if (in instanceof MethodInsnNode) {
                MethodInsnNode x = (MethodInsnNode) in;
                x.owner = r.mapType(x.owner);
                x.desc = r.mapMethodDesc(x.desc);
            } else if (in instanceof FieldInsnNode) {
                FieldInsnNode x = (FieldInsnNode) in;
                x.owner = r.mapType(x.owner);
                x.desc = r.mapDesc(x.desc);
            } else if (in instanceof LdcInsnNode && ((LdcInsnNode) in).cst instanceof Type) {
                ((LdcInsnNode) in).cst = r.mapValue(((LdcInsnNode) in).cst);
            } else if (in instanceof MultiANewArrayInsnNode) {
                ((MultiANewArrayInsnNode) in).desc = r.mapDesc(((MultiANewArrayInsnNode) in).desc);
            } else if (in instanceof InvokeDynamicInsnNode) {
                InvokeDynamicInsnNode x = (InvokeDynamicInsnNode) in;
                x.desc = r.mapMethodDesc(x.desc);
                for (int i = 0; i < x.bsmArgs.length; i++) x.bsmArgs[i] = r.mapValue(x.bsmArgs[i]);
            } else if (in instanceof FrameNode) {
                FrameNode f = (FrameNode) in;
                if (f.local != null) for (int i = 0; i < f.local.size(); i++) if (f.local.get(i) instanceof String) f.local.set(i, r.mapType((String) f.local.get(i)));
                if (f.stack != null) for (int i = 0; i < f.stack.size(); i++) if (f.stack.get(i) instanceof String) f.stack.set(i, r.mapType((String) f.stack.get(i)));
            }
        }
        if (m.localVariables != null) for (LocalVariableNode lv : m.localVariables) { lv.desc = r.mapDesc(lv.desc); lv.signature = null; }
        if (m.tryCatchBlocks != null) for (TryCatchBlockNode tc : m.tryCatchBlocks) if (tc.type != null) tc.type = r.mapType(tc.type);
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
        if (!cls.startsWith(owner + "$") || copied.contains(cls) || j.renamed.containsKey(cls)) return;
        Path dst = genDir.resolve(cls + ".class");
        Path src = realDir.resolve(cls + ".class");
        String as = cls;
        if (Files.isRegularFile(dst)) {
            // the compiled class's own nested class of this name: vanilla's, if it is the same class (one ShimGen
            // took as it is); an anonymous class of the hand-written source otherwise, and vanilla's comes beside it
            if (!cls.substring(owner.length() + 1).matches("\\d+") || !Files.isRegularFile(src) || sameShape(read(dst), read(src))) return;
            as = owner + "$sc_" + cls.substring(owner.length() + 1);
            j.renamed.put(cls, as);
            dst = genDir.resolve(as + ".class");
        }
        if (!Files.isRegularFile(src)) { j.log.append("  MISSING nested ").append(cls).append('\n'); return; }
        copied.add(cls);
        ClassNode nc = read(src);
        if (!as.equals(cls)) {
            ClassNode rn = new ClassNode();
            nc.accept(new jdk.internal.org.objectweb.asm.commons.ClassRemapper(rn,
                new jdk.internal.org.objectweb.asm.commons.SimpleRemapper(cls, as)));
            nc = rn;
        }
        Files.createDirectories(dst.getParent());
        write(nc, dst);
        copiedClasses++;
        j.log.append("  class ").append(cls).append(as.equals(cls) ? "" : " as " + as).append('\n');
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

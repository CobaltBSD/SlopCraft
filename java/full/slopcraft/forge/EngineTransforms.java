/* EngineTransforms - a coremod's transformer or a Mixin, applied to one of the engine's classes.
 *
 * A transformer is written against vanilla's bytecode: it finds the method it patches and the call or the field
 * it hooks inside it (Serene Seasons' World.isRainingAt and its getBiome call, a Mixin's @Inject at an INVOKE). The
 * engine's classes are the shim's - hand-written members over the engine, generated ones elsewhere - and a patch
 * looking for vanilla's code in them does not find it. So for a class the engine owns, LaunchClassLoader hands the
 * transformers vanilla's own bytes of it (the jar keeps them under sc_vanilla/, Forge-patched and SRG-named as the
 * game's classes are), and what they changed is carried into the shim's class:
 *
 *  - a method they changed or added, with its new body - over the shim's, where the shim has it: the transformed
 *    vanilla code then runs, over the members around it, which are the shim's (wired to the engine, or vanilla's
 *    own through java/tools/Transplant.java);
 *  - fields and interfaces they added (a Mixin's own state, an accessor's interface), and the access a transformer
 *    widened (an access transformer);
 *  - not a constructor or a static initializer: the shim's set up the engine's view, and a patch into vanilla's is
 *    left out (logged once).
 *
 * The engine's own code (C) runs what the engine runs: a patch takes effect for the Java that calls the method -
 * the mods, the shim's own Java - not for the engine's simulation of the same thing. */
package slopcraft.forge;

import java.io.InputStream;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.tree.AbstractInsnNode;
import org.objectweb.asm.tree.ClassNode;
import org.objectweb.asm.tree.FieldInsnNode;
import org.objectweb.asm.tree.FieldNode;
import org.objectweb.asm.tree.IincInsnNode;
import org.objectweb.asm.tree.IntInsnNode;
import org.objectweb.asm.tree.JumpInsnNode;
import org.objectweb.asm.tree.LabelNode;
import org.objectweb.asm.tree.LdcInsnNode;
import org.objectweb.asm.tree.LookupSwitchInsnNode;
import org.objectweb.asm.tree.MethodInsnNode;
import org.objectweb.asm.tree.MethodNode;
import org.objectweb.asm.tree.MultiANewArrayInsnNode;
import org.objectweb.asm.tree.TableSwitchInsnNode;
import org.objectweb.asm.tree.TypeInsnNode;
import org.objectweb.asm.tree.VarInsnNode;
import org.objectweb.asm.tree.InvokeDynamicInsnNode;

public final class EngineTransforms {
    private EngineTransforms() {}

    /** what LaunchClassLoader calls */
    public static final class Hook implements net.minecraft.launchwrapper.LaunchClassLoader.SCEngineClasses {
        @Override public byte[] vanilla(String className) { return EngineTransforms.vanilla(Hook.class.getClassLoader(), className); }
        @Override public byte[] merge(String className, byte[] shim, byte[] vanilla, byte[] transformed) {
            try { return EngineTransforms.merge(className, shim, vanilla, transformed); }
            catch (Throwable t) {
                Host.log(1, "forge: carrying the coremods' change of " + className + " into the engine's class failed: " + t);
                return shim;
            }
        }
        @Override public byte[] toNotch(byte[] deobf) { return NotchNames.toNotch(deobf); }
        @Override public byte[] fromNotch(byte[] notch) { return NotchNames.fromNotch(notch); }
    }

    /** vanilla's bytes of an engine class (the jar's sc_vanilla/), or null for a class that is not the engine's */
    public static byte[] vanilla(ClassLoader loader, String className) {
        try (InputStream in = loader.getResourceAsStream("sc_vanilla/" + className.replace('.', '/') + ".class")) {
            if (in == null) return null;
            java.io.ByteArrayOutputStream out = new java.io.ByteArrayOutputStream();
            byte[] b = new byte[8192];
            for (int n; (n = in.read(b)) > 0; ) out.write(b, 0, n);
            return out.toByteArray();
        } catch (Exception e) {
            return null;
        }
    }

    private static final java.util.Set<String> REPORTED = java.util.Collections.synchronizedSet(new java.util.HashSet<String>());

    /** the shim's class with what the transformers changed in vanilla's (vanilla -> transformed) carried into it;
     *  the shim's class as it is when they changed nothing */
    public static byte[] merge(String className, byte[] shim, byte[] vanilla, byte[] transformed) {
        if (transformed == null || transformed == vanilla || java.util.Arrays.equals(transformed, vanilla)) return shim;
        ClassNode s = read(shim), v = read(vanilla), t = read(transformed);
        Map<String, MethodNode> vm = new HashMap<>(), sm = new HashMap<>();
        for (MethodNode m : v.methods) vm.put(m.name + m.desc, m);
        for (MethodNode m : s.methods) sm.put(m.name + m.desc, m);
        Map<String, FieldNode> vf = new HashMap<>(), sf = new HashMap<>();
        for (FieldNode f : v.fields) vf.put(f.name, f);
        for (FieldNode f : s.fields) sf.put(f.name, f);
        List<String> changed = new ArrayList<>();
        // an access a transformer widened (an access transformer's rule: a mod reads a private field directly) is
        // a change of its own, though nothing is added
        int widened = 0;
        if (t.access != v.access && s.access != t.access) { s.access = t.access; widened++; }
        for (String i : t.interfaces) if (!v.interfaces.contains(i) && !s.interfaces.contains(i)) { s.interfaces.add(i); changed.add("implements " + i); }
        for (FieldNode f : t.fields) {
            FieldNode was = vf.get(f.name), here = sf.get(f.name);
            if (was == null) { if (here == null) { s.fields.add(f); changed.add("field " + f.name); } }
            else if (f.access != was.access && here != null && here.access != f.access) { here.access = f.access; widened++; }
        }
        for (MethodNode m : t.methods) {
            String k = m.name + m.desc;
            MethodNode was = vm.get(k), here = sm.get(k);
            // the same code, its access perhaps widened (an access transformer that makes a private method public
            // also turns the class's own invokespecial calls of it into invokevirtual: the same code still)
            if (was != null && code(was, v.name).equals(code(m, v.name))) {
                if (m.access != was.access && here != null && here.access != m.access) { here.access = m.access; widened++; }
                continue;
            }
            if (m.name.equals("<init>") || m.name.equals("<clinit>")) {
                // what a Mixin adds to a constructor - its fields' initial values, after the super constructor - or
                // to the static initializer goes into the engine's class's own
                if (was != null && insertIntoInitializer(s, was, m, here)) { changed.add(m.name + m.desc + " (its additions)"); continue; }
                if (here != null) {
                    if (REPORTED.add(className + "." + k))
                        Host.log(1, "forge: a transformer changed vanilla's " + className + "." + m.name + m.desc
                                    + "; the engine's class keeps its own, so that change is not made");
                    continue;
                }
            }
            if (here != null && was != null && prependPrefix(s.name, was, m, here)) {
                changed.add(m.name + m.desc + " (at its start)");
                continue;
            }
            if (here != null && was != null && appendSuffix(was, m, here)) {
                changed.add(m.name + m.desc + " (at its end)");
                continue;
            }
            if (here != null && was != null && afterThreadCheck(was, m, here)) {
                changed.add(m.name + m.desc + " (at its start, the packet's handler)");
                continue;
            }
            // any other change: the transformed vanilla body takes the place of the engine's - where the engine's is
            // a stub, or vanilla's own body (java/tools/Transplant.java). One written by hand over the engine keeps
            // its own: vanilla's body would go through members that are the engine's views and come back to it
            // (World.getPrecipitationHeight asks the chunk, whose view asks the world)
            if (here != null && was != null && handWritten(here, s.name, was, v.name)) {
                if (REPORTED.add(className + "." + k))
                    Host.log(1, "forge: a transformer changed vanilla's " + className + "." + m.name + m.desc
                                + " in its middle; the engine's class has it written over the engine, so that change is not made");
                continue;
            }
            if (here != null) {
                here.instructions = m.instructions;
                here.tryCatchBlocks = m.tryCatchBlocks;
                here.localVariables = m.localVariables;
                here.maxStack = m.maxStack;
                here.maxLocals = m.maxLocals;
                here.access = m.access;
                here.visibleAnnotations = m.visibleAnnotations;
                here.invisibleAnnotations = m.invisibleAnnotations;
                here.signature = m.signature;
                here.exceptions = m.exceptions;
            } else s.methods.add(m);
            changed.add(m.name + m.desc);
        }
        if (changed.isEmpty() && widened == 0) return shim;
        if (changed.isEmpty()) changed.add(widened + " access(es) widened");
        if (REPORTED.add(className))
            Host.log(0, "forge: " + className + ": what the coremods changed in vanilla's class, in the engine's: " + changed);
        ClassWriter cw = new ClassWriter(ClassWriter.COMPUTE_MAXS);
        s.accept(cw);
        return cw.toByteArray();
    }

    /* The commonest patch puts a call at the top of a method (a hook, a Mixin's @Inject at HEAD, cancellable or not):
     * the transformed body is that prefix followed by vanilla's body untouched. Then the prefix goes before the
     * engine's own body instead of vanilla's replacing it, so the method keeps doing what the engine's does. The
     * prefix may jump only to where vanilla's body begins (a cancelled hook returns, the rest goes on). */
    static boolean prependPrefix(String owner, MethodNode vanilla, MethodNode transformed, MethodNode shim) {
        List<AbstractInsnNode> v = real(vanilla), t = real(transformed);
        int n = t.size() - v.size();
        if (n <= 0) return false;
        for (int i = 0; i < v.size(); i++) if (!insn(v.get(i), vanilla).equals(insn(t.get(n + i), transformed))) return false;
        AbstractInsnNode boundary = t.get(n);
        // the labels that mark the boundary (the target of a cancelled hook's jump past its return)
        java.util.Set<LabelNode> atBoundary = new java.util.HashSet<>();
        for (AbstractInsnNode in = boundary.getPrevious(); in != null && in.getOpcode() < 0; in = in.getPrevious())
            if (in instanceof LabelNode) atBoundary.add((LabelNode) in);
        Map<LabelNode, LabelNode> labels = new HashMap<>();
        LabelNode start = new LabelNode();
        for (LabelNode l : atBoundary) labels.put(l, start);
        org.objectweb.asm.tree.InsnList prefix = new org.objectweb.asm.tree.InsnList();
        for (AbstractInsnNode in = transformed.instructions.getFirst(); in != null && in != boundary; in = in.getNext()) {
            if (in instanceof LabelNode) { if (!atBoundary.contains(in)) labels.put((LabelNode) in, new LabelNode()); continue; }
        }
        for (AbstractInsnNode in = transformed.instructions.getFirst(); in != null && in != boundary; in = in.getNext()) {
            if (in instanceof org.objectweb.asm.tree.FrameNode || in instanceof org.objectweb.asm.tree.LineNumberNode) continue;
            if (in instanceof LabelNode) { if (!atBoundary.contains(in)) prefix.add(labels.get(in)); continue; }
            if (in instanceof JumpInsnNode && labels.get(((JumpInsnNode) in).label) == null) return false;
            if ((in instanceof TableSwitchInsnNode) || (in instanceof LookupSwitchInsnNode)) return false;
            if (in instanceof JumpInsnNode && labels.get(((JumpInsnNode) in).label) != start) return false;   // a frame would be needed there
            prefix.add(in.clone(labels));
        }
        if (transformed.tryCatchBlocks != null)
            for (org.objectweb.asm.tree.TryCatchBlockNode tc : transformed.tryCatchBlocks)
                if (labels.containsKey(tc.start) && labels.get(tc.start) != start) return false;
        prefix.add(start);
        // the frame where the prefix rejoins: the method's entry frame
        List<Object> locals = new ArrayList<>();
        if ((shim.access & org.objectweb.asm.Opcodes.ACC_STATIC) == 0) locals.add(shim.name.equals("<init>") ? org.objectweb.asm.Opcodes.UNINITIALIZED_THIS : owner);
        for (org.objectweb.asm.Type a : org.objectweb.asm.Type.getArgumentTypes(shim.desc)) {
            switch (a.getSort()) {
                case org.objectweb.asm.Type.BOOLEAN: case org.objectweb.asm.Type.BYTE: case org.objectweb.asm.Type.CHAR:
                case org.objectweb.asm.Type.SHORT: case org.objectweb.asm.Type.INT: locals.add(org.objectweb.asm.Opcodes.INTEGER); break;
                case org.objectweb.asm.Type.FLOAT: locals.add(org.objectweb.asm.Opcodes.FLOAT); break;
                case org.objectweb.asm.Type.LONG: locals.add(org.objectweb.asm.Opcodes.LONG); break;
                case org.objectweb.asm.Type.DOUBLE: locals.add(org.objectweb.asm.Opcodes.DOUBLE); break;
                default: locals.add(a.getInternalName()); break;
            }
        }
        boolean jumps = false;
        for (AbstractInsnNode in = prefix.getFirst(); in != null; in = in.getNext()) if (in instanceof JumpInsnNode) jumps = true;
        boolean shimFrameFirst = false;
        for (AbstractInsnNode in = shim.instructions.getFirst(); in != null; in = in.getNext()) {
            if (in instanceof org.objectweb.asm.tree.FrameNode) { shimFrameFirst = true; break; }
            if (in.getOpcode() >= 0) break;
        }
        if (jumps && !shimFrameFirst)
            prefix.add(new org.objectweb.asm.tree.FrameNode(org.objectweb.asm.Opcodes.F_NEW, locals.size(), locals.toArray(), 0, new Object[0]));
        if (!(shim.access == transformed.access)) shim.access = transformed.access;
        shim.instructions.insert(prefix);
        shim.maxLocals = Math.max(shim.maxLocals, transformed.maxLocals);
        shim.maxStack = Math.max(shim.maxStack, transformed.maxStack);
        return true;
    }

    /* A constructor or static initializer the transformer added straight-line code to at one place (after the super
     * constructor, for a constructor), the rest vanilla's: that code, after the engine's own super constructor call
     * (or at the top of its static initializer). A constructor that hands over to another one of the class
     * (this(...)) gets nothing: the one it calls does. */
    /** the engine's method is written by hand: neither a generated stub (it reports itself through
     *  slopcraft.forge.Stub) nor vanilla's own body */
    static boolean handWritten(MethodNode shim, String shimOwner, MethodNode vanilla, String vanillaOwner) {
        for (AbstractInsnNode in = shim.instructions.getFirst(); in != null; in = in.getNext())
            if (in instanceof MethodInsnNode && ((MethodInsnNode) in).owner.equals("slopcraft/forge/Stub")) return false;
        return !code(shim, shimOwner).equals(code(vanilla, vanillaOwner));
    }

    /* The other common patch puts a call at the end of a method, before its return (a hook after vanilla's work:
     * Xaero's minimap after NetHandlerPlayClient.handleJoinGame): the transformed body is vanilla's up to its last
     * instruction, the call, then vanilla's return. The call goes before every return of the engine's body. Straight
     * code only, that leaves the operand stack as it found it (a value being returned stays under it). */
    static boolean appendSuffix(MethodNode vanilla, MethodNode transformed, MethodNode shim) {
        List<AbstractInsnNode> v = real(vanilla), t = real(transformed);
        int n = t.size() - v.size();
        if (n <= 0 || v.isEmpty()) return false;
        int ret = v.get(v.size() - 1).getOpcode();
        if (ret < org.objectweb.asm.Opcodes.IRETURN || ret > org.objectweb.asm.Opcodes.RETURN) return false;
        if (t.get(t.size() - 1).getOpcode() != ret) return false;
        for (int i = 0; i < v.size() - 1; i++) if (!insn(v.get(i), vanilla).equals(insn(t.get(i), transformed))) return false;
        int from = v.size() - 1, to = t.size() - 1;
        if (!balanced(t, from, to)) return false;
        Map<LabelNode, LabelNode> labels = new HashMap<>();
        for (AbstractInsnNode in = transformed.instructions.getFirst(); in != null; in = in.getNext())
            if (in instanceof LabelNode) labels.put((LabelNode) in, new LabelNode());
        for (int i = from; i < to; i++) {
            AbstractInsnNode in = t.get(i);
            if (in instanceof JumpInsnNode || in instanceof TableSwitchInsnNode || in instanceof LookupSwitchInsnNode) return false;
        }
        List<AbstractInsnNode> returns = new ArrayList<>();
        for (AbstractInsnNode in = shim.instructions.getFirst(); in != null; in = in.getNext())
            if (in.getOpcode() >= org.objectweb.asm.Opcodes.IRETURN && in.getOpcode() <= org.objectweb.asm.Opcodes.RETURN) returns.add(in);
        if (returns.isEmpty()) return false;
        for (AbstractInsnNode r : returns) {
            org.objectweb.asm.tree.InsnList add = new org.objectweb.asm.tree.InsnList();
            for (int i = from; i < to; i++) add.add(t.get(i).clone(labels));
            shim.instructions.insertBefore(r, add);
        }
        shim.maxStack = Math.max(shim.maxStack, transformed.maxStack) + 2;
        return true;
    }

    /* A packet handler of vanilla's begins with PacketThreadUtil.checkThreadAndEnqueue (off the game's thread it
     * hands the packet over and returns), and a hook into one goes right after it (Xaero's minimap, in
     * NetHandlerPlayClient.handleJoinGame): the start of the handler's work on the game's thread. The engine handles
     * the packet itself; the layer calls the handler where it does (slopcraft.forge.Events), and the hook goes at the
     * start of the engine's body. */
    static boolean afterThreadCheck(MethodNode vanilla, MethodNode transformed, MethodNode shim) {
        List<AbstractInsnNode> v = real(vanilla), t = real(transformed);
        int k = -1;
        for (int i = 0; i < v.size() && i < 6; i++) {
            AbstractInsnNode in = v.get(i);
            if (in.getOpcode() == org.objectweb.asm.Opcodes.INVOKESTATIC && ((MethodInsnNode) in).owner.equals("net/minecraft/network/PacketThreadUtil")) { k = i; break; }
        }
        if (k < 0) return false;
        int p = 0;
        while (p < v.size() && p < t.size() && insn(v.get(p), vanilla).equals(insn(t.get(p), transformed))) p++;
        int q = 0;
        while (q < v.size() - p && q < t.size() - p && insn(v.get(v.size() - 1 - q), vanilla).equals(insn(t.get(t.size() - 1 - q), transformed))) q++;
        if (p + q != v.size() || t.size() - q <= p) return false;
        int end = t.size() - q;
        while (p > k + 1 && insn(t.get(p - 1), transformed).equals(insn(t.get(end - 1), transformed))) { p--; end--; }
        if (p != k + 1 || !balanced(t, p, end)) return false;
        Map<LabelNode, LabelNode> labels = new HashMap<>();
        for (AbstractInsnNode in = transformed.instructions.getFirst(); in != null; in = in.getNext())
            if (in instanceof LabelNode) labels.put((LabelNode) in, new LabelNode());
        org.objectweb.asm.tree.InsnList add = new org.objectweb.asm.tree.InsnList();
        for (int i = p; i < end; i++) {
            AbstractInsnNode in = t.get(i);
            if (in instanceof JumpInsnNode || in instanceof TableSwitchInsnNode || in instanceof LookupSwitchInsnNode
                || in.getOpcode() == org.objectweb.asm.Opcodes.ATHROW
                || (in.getOpcode() >= org.objectweb.asm.Opcodes.IRETURN && in.getOpcode() <= org.objectweb.asm.Opcodes.RETURN)) return false;
            add.add(in.clone(labels));
        }
        shim.instructions.insert(add);
        shim.maxStack = Math.max(shim.maxStack, transformed.maxStack);
        return true;
    }

    static boolean insertIntoInitializer(ClassNode s, MethodNode vanilla, MethodNode transformed, MethodNode shim) {
        List<AbstractInsnNode> v = real(vanilla), t = real(transformed);
        int p = 0;
        while (p < v.size() && p < t.size() && insn(v.get(p), vanilla).equals(insn(t.get(p), transformed))) p++;
        int q = 0;
        while (q < v.size() - p && q < t.size() - p && insn(v.get(v.size() - 1 - q), vanilla).equals(insn(t.get(t.size() - 1 - q), transformed))) q++;
        if (p + q != v.size() || t.size() - q <= p) return false;
        boolean ctor = vanilla.name.equals("<init>");
        int superAt = -1;
        if (ctor) {
            for (int i = 0; i < v.size(); i++) {
                AbstractInsnNode in = v.get(i);
                if (in.getOpcode() == org.objectweb.asm.Opcodes.INVOKESPECIAL && ((MethodInsnNode) in).name.equals("<init>")
                    && (((MethodInsnNode) in).owner.equals(s.superName) || ((MethodInsnNode) in).owner.equals(s.name))) { superAt = i; break; }
            }
            if (superAt < 0 || p <= superAt) return false;
        }
        // the longest common prefix may take the inserted code's first instruction for vanilla's next one (both an
        // ALOAD 0: "this.x = new X()" put before "this.y = ..."): the insertion is the run that leaves the operand
        // stack as it found it, so slide it back while it does not and an earlier start is the same code
        int end = t.size() - q;
        while (!balanced(t, p, end) && p - 1 > superAt && insn(t.get(p - 1), transformed).equals(insn(t.get(end - 1), transformed))) { p--; end--; }
        if (!balanced(t, p, end)) return false;
        Map<LabelNode, LabelNode> labels = new HashMap<>();
        for (AbstractInsnNode in = transformed.instructions.getFirst(); in != null; in = in.getNext())
            if (in instanceof LabelNode) labels.put((LabelNode) in, new LabelNode());
        org.objectweb.asm.tree.InsnList add = new org.objectweb.asm.tree.InsnList();
        for (int i = p; i < end; i++) {
            AbstractInsnNode in = t.get(i);
            if (in instanceof JumpInsnNode || in instanceof TableSwitchInsnNode || in instanceof LookupSwitchInsnNode
                || in.getOpcode() == org.objectweb.asm.Opcodes.RETURN || in.getOpcode() == org.objectweb.asm.Opcodes.ATHROW) return false;
            add.add(in.clone(labels));
        }
        if (shim == null) {
            if (ctor) return false;
            MethodNode ci = new MethodNode(org.objectweb.asm.Opcodes.ACC_STATIC, "<clinit>", "()V", null, null);
            ci.instructions.add(add);
            ci.instructions.add(new org.objectweb.asm.tree.InsnNode(org.objectweb.asm.Opcodes.RETURN));
            s.methods.add(ci);
            return true;
        }
        if (!ctor) { shim.instructions.insert(add); shim.maxStack = Math.max(shim.maxStack, transformed.maxStack); return true; }
        for (AbstractInsnNode in = shim.instructions.getFirst(); in != null; in = in.getNext()) {
            if (in.getOpcode() != org.objectweb.asm.Opcodes.INVOKESPECIAL || !((MethodInsnNode) in).name.equals("<init>")) continue;
            MethodInsnNode call = (MethodInsnNode) in;
            if (call.owner.equals(s.name)) return true;                 // this(...): the constructor it calls has it
            if (!call.owner.equals(s.superName)) continue;              // a new object made before the super call
            shim.instructions.insert(call, add);
            shim.maxStack = Math.max(shim.maxStack, transformed.maxStack);
            shim.maxLocals = Math.max(shim.maxLocals, transformed.maxLocals);
            return true;
        }
        return false;
    }

    /* whether the instructions [from, to) take nothing from the operand stack that they did not put there and leave
     *  it as they found it (straight-line code; false for an instruction this does not know the effect of) */
    static boolean balanced(List<AbstractInsnNode> code, int from, int to) {
        int depth = 0;
        for (int i = from; i < to; i++) {
            AbstractInsnNode in = code.get(i);
            int op = in.getOpcode();
            int pop, push;
            if (in instanceof MethodInsnNode || in instanceof InvokeDynamicInsnNode) {
                String desc = in instanceof MethodInsnNode ? ((MethodInsnNode) in).desc : ((InvokeDynamicInsnNode) in).desc;
                pop = 0;
                for (org.objectweb.asm.Type a : org.objectweb.asm.Type.getArgumentTypes(desc)) pop += a.getSize();
                if (op != org.objectweb.asm.Opcodes.INVOKESTATIC && op != org.objectweb.asm.Opcodes.INVOKEDYNAMIC) pop++;
                push = org.objectweb.asm.Type.getReturnType(desc).getSize();
            } else if (in instanceof FieldInsnNode) {
                int sz = org.objectweb.asm.Type.getType(((FieldInsnNode) in).desc).getSize();
                switch (op) {
                    case org.objectweb.asm.Opcodes.GETSTATIC: pop = 0; push = sz; break;
                    case org.objectweb.asm.Opcodes.PUTSTATIC: pop = sz; push = 0; break;
                    case org.objectweb.asm.Opcodes.GETFIELD: pop = 1; push = sz; break;
                    default: pop = 1 + sz; push = 0; break;
                }
            } else if (in instanceof VarInsnNode) {
                boolean wide = op == org.objectweb.asm.Opcodes.LLOAD || op == org.objectweb.asm.Opcodes.DLOAD
                               || op == org.objectweb.asm.Opcodes.LSTORE || op == org.objectweb.asm.Opcodes.DSTORE;
                boolean load = op >= org.objectweb.asm.Opcodes.ILOAD && op <= org.objectweb.asm.Opcodes.ALOAD;
                pop = load ? 0 : wide ? 2 : 1;
                push = load ? (wide ? 2 : 1) : 0;
            } else if (in instanceof LdcInsnNode) {
                Object c = ((LdcInsnNode) in).cst;
                pop = 0; push = c instanceof Long || c instanceof Double ? 2 : 1;
            } else if (in instanceof TypeInsnNode) {
                pop = op == org.objectweb.asm.Opcodes.NEW ? 0 : 1; push = 1;
            } else if (in instanceof IntInsnNode) {
                pop = op == org.objectweb.asm.Opcodes.NEWARRAY ? 1 : 0; push = 1;
            } else if (in instanceof IincInsnNode) {
                pop = 0; push = 0;
            } else if (in instanceof MultiANewArrayInsnNode) {
                pop = ((MultiANewArrayInsnNode) in).dims; push = 1;
            } else {
                switch (op) {
                    case org.objectweb.asm.Opcodes.NOP: pop = 0; push = 0; break;
                    case org.objectweb.asm.Opcodes.ACONST_NULL: case org.objectweb.asm.Opcodes.ICONST_M1: case org.objectweb.asm.Opcodes.ICONST_0:
                    case org.objectweb.asm.Opcodes.ICONST_1: case org.objectweb.asm.Opcodes.ICONST_2: case org.objectweb.asm.Opcodes.ICONST_3:
                    case org.objectweb.asm.Opcodes.ICONST_4: case org.objectweb.asm.Opcodes.ICONST_5: case org.objectweb.asm.Opcodes.FCONST_0:
                    case org.objectweb.asm.Opcodes.FCONST_1: case org.objectweb.asm.Opcodes.FCONST_2: pop = 0; push = 1; break;
                    case org.objectweb.asm.Opcodes.LCONST_0: case org.objectweb.asm.Opcodes.LCONST_1: case org.objectweb.asm.Opcodes.DCONST_0:
                    case org.objectweb.asm.Opcodes.DCONST_1: pop = 0; push = 2; break;
                    case org.objectweb.asm.Opcodes.DUP: pop = 1; push = 2; break;
                    case org.objectweb.asm.Opcodes.DUP_X1: pop = 2; push = 3; break;
                    case org.objectweb.asm.Opcodes.DUP_X2: pop = 3; push = 4; break;
                    case org.objectweb.asm.Opcodes.DUP2: pop = 2; push = 4; break;
                    case org.objectweb.asm.Opcodes.POP: pop = 1; push = 0; break;
                    case org.objectweb.asm.Opcodes.POP2: pop = 2; push = 0; break;
                    case org.objectweb.asm.Opcodes.SWAP: pop = 2; push = 2; break;
                    case org.objectweb.asm.Opcodes.ARRAYLENGTH: pop = 1; push = 1; break;
                    case org.objectweb.asm.Opcodes.AALOAD: case org.objectweb.asm.Opcodes.IALOAD: case org.objectweb.asm.Opcodes.BALOAD:
                    case org.objectweb.asm.Opcodes.CALOAD: case org.objectweb.asm.Opcodes.SALOAD: case org.objectweb.asm.Opcodes.FALOAD: pop = 2; push = 1; break;
                    case org.objectweb.asm.Opcodes.AASTORE: case org.objectweb.asm.Opcodes.IASTORE: case org.objectweb.asm.Opcodes.BASTORE:
                    case org.objectweb.asm.Opcodes.CASTORE: case org.objectweb.asm.Opcodes.SASTORE: case org.objectweb.asm.Opcodes.FASTORE: pop = 3; push = 0; break;
                    case org.objectweb.asm.Opcodes.IADD: case org.objectweb.asm.Opcodes.ISUB: case org.objectweb.asm.Opcodes.IMUL:
                    case org.objectweb.asm.Opcodes.IDIV: case org.objectweb.asm.Opcodes.IAND: case org.objectweb.asm.Opcodes.IOR:
                    case org.objectweb.asm.Opcodes.FADD: case org.objectweb.asm.Opcodes.FSUB: case org.objectweb.asm.Opcodes.FMUL:
                    case org.objectweb.asm.Opcodes.FDIV: case org.objectweb.asm.Opcodes.FCMPL: case org.objectweb.asm.Opcodes.FCMPG: pop = 2; push = 1; break;
                    case org.objectweb.asm.Opcodes.I2F: case org.objectweb.asm.Opcodes.F2I: case org.objectweb.asm.Opcodes.INEG:
                    case org.objectweb.asm.Opcodes.FNEG: case org.objectweb.asm.Opcodes.CHECKCAST: pop = 1; push = 1; break;
                    case org.objectweb.asm.Opcodes.I2D: case org.objectweb.asm.Opcodes.I2L: case org.objectweb.asm.Opcodes.F2D:
                    case org.objectweb.asm.Opcodes.F2L: pop = 1; push = 2; break;
                    case org.objectweb.asm.Opcodes.MONITORENTER: case org.objectweb.asm.Opcodes.MONITOREXIT: pop = 1; push = 0; break;
                    default: return false;
                }
            }
            depth -= pop;
            if (depth < 0) return false;
            depth += push;
        }
        return depth == 0;
    }

    private static List<AbstractInsnNode> real(MethodNode m) {
        List<AbstractInsnNode> out = new ArrayList<>();
        for (AbstractInsnNode in = m.instructions.getFirst(); in != null; in = in.getNext()) if (in.getOpcode() >= 0) out.add(in);
        return out;
    }

    /* one instruction as text, jumps by the position of their target among the method's real instructions */
    private static String insn(AbstractInsnNode in, MethodNode m) {
        StringBuilder sb = new StringBuilder().append(in.getOpcode());
        if (in instanceof MethodInsnNode) { MethodInsnNode x = (MethodInsnNode) in; sb.append(' ').append(x.owner).append('.').append(x.name).append(x.desc); }
        else if (in instanceof FieldInsnNode) { FieldInsnNode x = (FieldInsnNode) in; sb.append(' ').append(x.owner).append('.').append(x.name).append(x.desc); }
        else if (in instanceof VarInsnNode) sb.append(' ').append(((VarInsnNode) in).var);
        else if (in instanceof IntInsnNode) sb.append(' ').append(((IntInsnNode) in).operand);
        else if (in instanceof LdcInsnNode) sb.append(' ').append(((LdcInsnNode) in).cst);
        else if (in instanceof TypeInsnNode) sb.append(' ').append(((TypeInsnNode) in).desc);
        else if (in instanceof IincInsnNode) sb.append(' ').append(((IincInsnNode) in).var).append(',').append(((IincInsnNode) in).incr);
        else if (in instanceof JumpInsnNode) {
            AbstractInsnNode target = ((JumpInsnNode) in).label;
            while (target != null && target.getOpcode() < 0) target = target.getNext();
            sb.append(" ->").append(target == null ? -1 : indexFromEnd(target));
        }
        return sb.toString();
    }

    private static int indexFromEnd(AbstractInsnNode in) {
        int k = 0;
        for (AbstractInsnNode x = in; x != null; x = x.getNext()) if (x.getOpcode() >= 0) k++;
        return k;
    }

    private static ClassNode read(byte[] b) {
        ClassNode n = new ClassNode();
        new ClassReader(b).accept(n, ClassReader.EXPAND_FRAMES);
        return n;
    }

    /* a method's instructions, operand for operand (labels by their order): two with the same are the same code */
    private static String code(MethodNode m, String owner) {
        StringBuilder sb = new StringBuilder();
        Map<LabelNode, Integer> labels = new HashMap<>();
        for (AbstractInsnNode in = m.instructions.getFirst(); in != null; in = in.getNext())
            if (in instanceof LabelNode) labels.put((LabelNode) in, labels.size());
        for (AbstractInsnNode in = m.instructions.getFirst(); in != null; in = in.getNext()) {
            int op = in.getOpcode();
            if (op < 0) continue;
            if (op == org.objectweb.asm.Opcodes.INVOKESPECIAL && in instanceof MethodInsnNode && !((MethodInsnNode) in).name.equals("<init>")
                && ((MethodInsnNode) in).owner.equals(owner)) op = org.objectweb.asm.Opcodes.INVOKEVIRTUAL;
            sb.append(op);
            if (in instanceof MethodInsnNode) { MethodInsnNode x = (MethodInsnNode) in; sb.append(' ').append(x.owner).append('.').append(x.name).append(x.desc); }
            else if (in instanceof FieldInsnNode) { FieldInsnNode x = (FieldInsnNode) in; sb.append(' ').append(x.owner).append('.').append(x.name).append(x.desc); }
            else if (in instanceof VarInsnNode) sb.append(' ').append(((VarInsnNode) in).var);
            else if (in instanceof IntInsnNode) sb.append(' ').append(((IntInsnNode) in).operand);
            else if (in instanceof LdcInsnNode) sb.append(' ').append(((LdcInsnNode) in).cst);
            else if (in instanceof TypeInsnNode) sb.append(' ').append(((TypeInsnNode) in).desc);
            else if (in instanceof IincInsnNode) sb.append(' ').append(((IincInsnNode) in).var).append(',').append(((IincInsnNode) in).incr);
            else if (in instanceof JumpInsnNode) sb.append(" L").append(labels.get(((JumpInsnNode) in).label));
            else if (in instanceof TableSwitchInsnNode) {
                TableSwitchInsnNode x = (TableSwitchInsnNode) in;
                sb.append(' ').append(x.min).append('-').append(x.max).append(" L").append(labels.get(x.dflt));
                for (LabelNode l : x.labels) sb.append(" L").append(labels.get(l));
            } else if (in instanceof LookupSwitchInsnNode) {
                LookupSwitchInsnNode x = (LookupSwitchInsnNode) in;
                sb.append(' ').append(x.keys).append(" L").append(labels.get(x.dflt));
                for (LabelNode l : x.labels) sb.append(" L").append(labels.get(l));
            } else if (in instanceof MultiANewArrayInsnNode) sb.append(' ').append(((MultiANewArrayInsnNode) in).desc).append(((MultiANewArrayInsnNode) in).dims);
            else if (in instanceof InvokeDynamicInsnNode) sb.append(' ').append(((InvokeDynamicInsnNode) in).name).append(((InvokeDynamicInsnNode) in).desc);
            sb.append(';');
        }
        sb.append('|').append(m.tryCatchBlocks == null ? 0 : m.tryCatchBlocks.size());
        return sb.toString();
    }
}

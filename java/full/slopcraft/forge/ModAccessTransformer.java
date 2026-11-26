/* ModAccessTransformer - FML's ModAccessTransformer: the access transformer a mod names in its manifest
 * (FMLAT: tf_at.cfg, read from the jar's META-INF), applied to the game's classes as they are defined. Forge's own
 * forge_at.cfg is applied by ShimGen when the shim is built; a mod's cannot be, so it is applied here, the way FML
 * applies both: a line "<access>[-f|+f] <class> [<member>[<descriptor>] | * | *()]" in SRG member names widens the
 * class, one field or method, every field (*) or every method (*()). A method made non-private is called with
 * invokevirtual inside its class, as FML's transformer rewrites it.
 *
 * It is one of the game class loader's transformers, registered before vanilla's Bootstrap runs (Host.boot), so the
 * classes a mod widens are defined widened. */
package slopcraft.forge;

import java.io.File;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.jar.JarEntry;
import java.util.jar.JarFile;
import java.util.jar.Manifest;

import net.minecraft.launchwrapper.IClassTransformer;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.FieldVisitor;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.Type;

public final class ModAccessTransformer implements IClassTransformer {
    private static final int API = Opcodes.ASM9;

    /** one rule: the access to give (ACC_PUBLIC, ACC_PROTECTED, 0 for package, ACC_PRIVATE), the final flag change */
    static final class Rule {
        final int access; final int fin;      // fin: 0 keep, 1 remove (-f), 2 add (+f)
        final String member, desc;            // member null: the class itself; "*": every field; "*()": every method
        Rule(int access, int fin, String member, String desc) { this.access = access; this.fin = fin; this.member = member; this.desc = desc; }
    }

    private static final Map<String, List<Rule>> RULES = new HashMap<>();
    private static boolean installed;

    /** The C side calls this as soon as the JVM is up, before it loads the layer's own classes (whose verification
     *  would define some of vanilla's - EntityLivingBase, TextureAtlasSprite - before the rules exist). */
    public static void installFor(String gameDir) { install(new File(gameDir, "mods")); }

    /** Reads every mod jar's FMLAT file and registers the transformer when there is any rule. */
    public static void install(File modsDir) {
        if (installed) return;
        installed = true;
        File[] files = modsDir == null ? null : modsDir.listFiles();
        if (files == null) return;
        int n = 0;
        for (File f : files) {
            String low = f.getName().toLowerCase(Locale.ROOT);
            if (!f.isFile() || !(low.endsWith(".jar") || low.endsWith(".zip")) || SkippedJars.skipped(f)) continue;
            try (JarFile jf = new JarFile(f)) {
                Manifest mf = jf.getManifest();
                String at = mf == null ? null : mf.getMainAttributes().getValue("FMLAT");
                if (at == null || at.trim().isEmpty()) continue;
                for (String name : at.trim().split("\\s+")) {
                    JarEntry e = jf.getJarEntry("META-INF/" + name);
                    if (e == null) { Host.log(1, "forge: " + f.getName() + " names access transformer " + name + ", which it does not have"); continue; }
                    try (InputStream in = jf.getInputStream(e)) { n += parse(new String(ModLoader.readAll(in), StandardCharsets.UTF_8)); }
                }
                RULE_JARS.add(f);
            } catch (Exception ex) {
                Host.log(1, "forge: could not read the access transformer of " + f.getName() + ": " + ex);
            }
        }
        if (n == 0) return;
        ClassLoader own = ModAccessTransformer.class.getClassLoader();
        if (own instanceof net.minecraft.launchwrapper.LaunchClassLoader) {
            ((net.minecraft.launchwrapper.LaunchClassLoader) own).registerTransformer(ModAccessTransformer.class.getName());
            Host.log(0, "forge: " + n + " access transformer rule(s) from the mods, on " + RULES.size() + " class(es)");
            try {
                java.lang.reflect.Field f = net.minecraft.launchwrapper.LaunchClassLoader.class.getDeclaredField("cachedClasses");
                f.setAccessible(true);
                Map<?, ?> loaded = (Map<?, ?>) f.get(own);
                for (String c : RULES.keySet())
                    if (loaded.containsKey(c)) Host.log(1, "forge: access transformer: " + c + " was defined before the mods' rules could apply");
            } catch (ReflectiveOperationException ignored) { /* nothing to say */ }
        }
    }

    /* A private member of one of the engine's classes is not in the shim at all (its generated source has only what a
     * mod can reach), so a rule widening it has nothing to widen: the member is added, with the descriptor and
     * static-ness the mod's own code uses it with (a field starts at its default; a method does nothing and returns
     * a neutral value). What the mod's classes reference is collected here, from the jars that carry the rules. */
    private static final Map<String, String[]> USES = new HashMap<>();     // owner.name[desc] -> {desc, "static"|""}
    /* The jars that carry rules, read for USES only when a rule names a member a class does not have - which is rare
     * (most rules widen what is there), so the jars' classes are not all parsed at every start-up for it. */
    private static final List<File> RULE_JARS = new ArrayList<>();
    private static boolean usesCollected;

    private static synchronized void collectUses() {
        if (usesCollected) return;
        usesCollected = true;
        for (File f : RULE_JARS) {
            try (JarFile jf = new JarFile(f)) { collectUses(jf); }
            catch (Exception ex) { Host.log(1, "forge: could not read " + f.getName() + " for its access transformer: " + ex); }
        }
    }

    private static void collectUses(JarFile jf) {
        for (JarEntry e : java.util.Collections.list(jf.entries())) {
            if (!e.getName().endsWith(".class")) continue;
            try (InputStream in = jf.getInputStream(e)) {
                new ClassReader(ModLoader.readAll(in)).accept(new ClassVisitor(API) {
                    @Override public MethodVisitor visitMethod(int a, String n, String d, String s, String[] x) {
                        return new MethodVisitor(API) {
                            @Override public void visitFieldInsn(int op, String owner, String name, String desc) {
                                String o = owner.replace('/', '.');
                                if (RULES.containsKey(o))
                                    USES.putIfAbsent(o + "." + name, new String[] {desc, op == Opcodes.GETSTATIC || op == Opcodes.PUTSTATIC ? "static" : ""});
                            }
                            @Override public void visitMethodInsn(int op, String owner, String name, String desc, boolean itf) {
                                String o = owner.replace('/', '.');
                                if (RULES.containsKey(o))
                                    USES.putIfAbsent(o + "." + name + desc, new String[] {desc, op == Opcodes.INVOKESTATIC ? "static" : ""});
                            }
                        };
                    }
                }, ClassReader.SKIP_DEBUG | ClassReader.SKIP_FRAMES);
            } catch (Exception ex) { /* not a class that can be read */ }
        }
    }

    static int parse(String text) {
        int n = 0;
        for (String line : text.split("\r?\n")) {
            int hash = line.indexOf('#');
            if (hash >= 0) line = line.substring(0, hash);
            line = line.trim();
            if (line.isEmpty()) continue;
            String[] p = line.split("\\s+");
            if (p.length < 2) continue;
            String mod = p[0];
            int fin = 0;
            if (mod.endsWith("-f")) { fin = 1; mod = mod.substring(0, mod.length() - 2); }
            else if (mod.endsWith("+f")) { fin = 2; mod = mod.substring(0, mod.length() - 2); }
            int access;
            switch (mod) {
                case "public": access = Opcodes.ACC_PUBLIC; break;
                case "protected": access = Opcodes.ACC_PROTECTED; break;
                case "private": access = Opcodes.ACC_PRIVATE; break;
                case "default": access = 0; break;
                default: continue;
            }
            String cls = p[1].replace('/', '.');
            String member = null, desc = null;
            if (p.length > 2) {
                String m = p[2];
                int paren = m.indexOf('(');
                if (m.equals("*()")) member = "*()";
                else if (paren > 0) { member = m.substring(0, paren); desc = m.substring(paren); }
                else member = m;
            }
            RULES.computeIfAbsent(cls, k -> new ArrayList<>()).add(new Rule(access, fin, member, desc));
            n++;
        }
        return n;
    }

    /** the wider of two accesses, as FML's AccessTransformer takes it: never narrows */
    static int widen(int current, Rule r) {
        int cur = current & (Opcodes.ACC_PUBLIC | Opcodes.ACC_PROTECTED | Opcodes.ACC_PRIVATE);
        int rank = rank(cur), want = rank(r.access);
        int acc = current;
        if (want > rank) acc = (current & ~(Opcodes.ACC_PUBLIC | Opcodes.ACC_PROTECTED | Opcodes.ACC_PRIVATE)) | r.access;
        if (r.fin == 1) acc &= ~Opcodes.ACC_FINAL;
        else if (r.fin == 2) acc |= Opcodes.ACC_FINAL;
        return acc;
    }

    private static int rank(int a) {
        if ((a & Opcodes.ACC_PUBLIC) != 0) return 3;
        if ((a & Opcodes.ACC_PROTECTED) != 0) return 2;
        if ((a & Opcodes.ACC_PRIVATE) != 0) return 0;
        return 1;
    }

    @Override
    public byte[] transform(String name, String transformedName, byte[] basic) {
        if (basic == null) return null;
        List<Rule> rules = RULES.get(transformedName);
        if (rules == null) return basic;
        ClassReader cr = new ClassReader(basic);
        ClassWriter cw = new ClassWriter(0);
        final String internal = transformedName.replace('.', '/');
        final java.util.Set<String> madeVirtual = new java.util.HashSet<>();
        // the methods that go from private to something else: their invokespecial calls become invokevirtual
        cr.accept(new ClassVisitor(API) {
            @Override public MethodVisitor visitMethod(int access, String n, String d, String s, String[] e) {
                if ((access & Opcodes.ACC_PRIVATE) != 0 && !n.equals("<init>")) {
                    int a = access;
                    for (Rule r : rules) if (matchesMethod(r, n, d)) a = widen(a, r);
                    if ((a & Opcodes.ACC_PRIVATE) == 0) madeVirtual.add(n + d);
                }
                return null;
            }
        }, ClassReader.SKIP_CODE);
        final java.util.Set<String> present = new java.util.HashSet<>();
        cr.accept(new ClassVisitor(API) {
            @Override public FieldVisitor visitField(int a, String n, String d, String s, Object v) { present.add(n); return null; }
            @Override public MethodVisitor visitMethod(int a, String n, String d, String s, String[] e) { present.add(n + d); return null; }
        }, ClassReader.SKIP_CODE);
        cr.accept(new ClassVisitor(API, cw) {
            @Override public void visitEnd() {
                for (Rule r : rules) {
                    if (r.member == null || r.member.startsWith("*")) continue;
                    String key = r.desc == null ? r.member : r.member + r.desc;
                    if (present.contains(key)) continue;
                    collectUses();
                    String[] use = USES.get(transformedName + "." + key);
                    if (use == null) continue;
                    int acc = r.access | (use[1].isEmpty() ? 0 : Opcodes.ACC_STATIC);
                    if (r.desc == null) {
                        FieldVisitor fv = super.visitField(acc, r.member, use[0], null, null);
                        if (fv != null) fv.visitEnd();
                    } else {
                        MethodVisitor mv = super.visitMethod(acc, r.member, r.desc, null, null);
                        mv.visitCode();
                        Type ret = Type.getReturnType(r.desc);
                        switch (ret.getSort()) {
                            case Type.VOID: mv.visitInsn(Opcodes.RETURN); break;
                            case Type.LONG: mv.visitInsn(Opcodes.LCONST_0); mv.visitInsn(Opcodes.LRETURN); break;
                            case Type.FLOAT: mv.visitInsn(Opcodes.FCONST_0); mv.visitInsn(Opcodes.FRETURN); break;
                            case Type.DOUBLE: mv.visitInsn(Opcodes.DCONST_0); mv.visitInsn(Opcodes.DRETURN); break;
                            case Type.OBJECT: case Type.ARRAY: mv.visitInsn(Opcodes.ACONST_NULL); mv.visitInsn(Opcodes.ARETURN); break;
                            default: mv.visitInsn(Opcodes.ICONST_0); mv.visitInsn(Opcodes.IRETURN); break;
                        }
                        int locals = (acc & Opcodes.ACC_STATIC) != 0 ? 0 : 1;
                        for (Type t : Type.getArgumentTypes(r.desc)) locals += t.getSize();
                        mv.visitMaxs(2, locals);
                        mv.visitEnd();
                    }
                    Host.log(0, "forge: access transformer: " + transformedName + "." + key + " is not in the shim (one of the engine's classes): added");
                }
                super.visitEnd();
            }
            @Override public void visit(int version, int access, String n, String sig, String sup, String[] ifs) {
                for (Rule r : rules) if (r.member == null) access = widen(access, r);
                super.visit(version, access, n, sig, sup, ifs);
            }
            @Override public void visitInnerClass(String n, String outer, String inner, int access) {
                if (n.equals(internal)) for (Rule r : rules) if (r.member == null) access = widen(access, r);
                super.visitInnerClass(n, outer, inner, access);
            }
            @Override public FieldVisitor visitField(int access, String n, String d, String s, Object v) {
                for (Rule r : rules) if (r.member != null && (r.member.equals("*") || (r.desc == null && r.member.equals(n)))) access = widen(access, r);
                return super.visitField(access, n, d, s, v);
            }
            @Override public MethodVisitor visitMethod(int access, String n, String d, String s, String[] e) {
                for (Rule r : rules) if (matchesMethod(r, n, d)) access = widen(access, r);
                MethodVisitor mv = super.visitMethod(access, n, d, s, e);
                if (madeVirtual.isEmpty()) return mv;
                return new MethodVisitor(API, mv) {
                    @Override public void visitMethodInsn(int op, String owner, String mn, String md, boolean itf) {
                        if (op == Opcodes.INVOKESPECIAL && owner.equals(internal) && madeVirtual.contains(mn + md)) op = Opcodes.INVOKEVIRTUAL;
                        super.visitMethodInsn(op, owner, mn, md, itf);
                    }
                };
            }
        }, 0);
        return cw.toByteArray();
    }

    private static boolean matchesMethod(Rule r, String n, String d) {
        if (r.member == null || n.equals("<clinit>")) return false;
        if (r.member.equals("*()")) return true;
        return r.desc != null && r.member.equals(n) && r.desc.equals(d);
    }
}

/* OptionalStripper - FML's ModAPITransformer: @Optional.Interface, @Optional.InterfaceList and @Optional.Method
 * for mods that are not installed. A class that implements another mod's API interface "optionally" has that
 * interface taken off it (and, with striprefs, every method whose descriptor names it), and a method marked
 * @Optional.Method for a missing mod is removed, before the class is defined - so IC2's generators, say, load
 * without BuildCraft's IMjConnector on the class path, as they do under FML.
 *
 * It is one of the game class loader's transformers (net.minecraft.launchwrapper.LaunchClassLoader), registered
 * by ModLoader once the mod list is known. A class whose constant pool never names Optional is passed through
 * without being parsed. */
package slopcraft.forge;

import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Set;

import net.minecraft.launchwrapper.IClassTransformer;
import org.objectweb.asm.AnnotationVisitor;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;

public final class OptionalStripper implements IClassTransformer {
    private static final byte[] MARK = "net/minecraftforge/fml/common/Optional$".getBytes(StandardCharsets.UTF_8);
    private static final String IFACE = "Lnet/minecraftforge/fml/common/Optional$Interface;";
    private static final String IFACE_LIST = "Lnet/minecraftforge/fml/common/Optional$InterfaceList;";
    private static final String METHOD = "Lnet/minecraftforge/fml/common/Optional$Method;";
    private static final int API = Opcodes.ASM9;

    @Override
    public byte[] transform(String name, String transformedName, byte[] basicClass) {
        if (basicClass == null || !contains(basicClass, MARK)) return basicClass;
        ClassReader cr = new ClassReader(basicClass);
        Collector c = new Collector();
        cr.accept(c, ClassReader.SKIP_CODE | ClassReader.SKIP_DEBUG | ClassReader.SKIP_FRAMES);
        Set<String> strip = new HashSet<>();
        Set<String> stripRefs = new HashSet<>();
        for (String[] i : c.interfaces) {
            if (present(i[1])) continue;
            String internal = i[0].replace('.', '/');
            strip.add(internal);
            if (!"false".equals(i[2])) stripRefs.add(internal);
        }
        Set<String> methods = new HashSet<>();
        for (String[] m : c.methods) if (!present(m[2])) methods.add(m[0] + m[1]);
        if (strip.isEmpty() && methods.isEmpty()) return basicClass;
        ClassWriter cw = new ClassWriter(0);
        cr.accept(new Stripper(cw, strip, stripRefs, methods), 0);
        return cw.toByteArray();
    }

    private static boolean present(String modid) {
        if (modid == null || modid.isEmpty()) return true;
        try { return net.minecraftforge.fml.common.Loader.isModLoaded(modid) || ModLoader.byId(modid) != null; }
        catch (Throwable t) { return ModLoader.byId(modid) != null; }
    }

    private static boolean contains(byte[] hay, byte[] needle) {
        outer:
        for (int i = 0, n = hay.length - needle.length; i <= n; i++) {
            for (int k = 0; k < needle.length; k++) if (hay[i + k] != needle[k]) continue outer;
            return true;
        }
        return false;
    }

    /** the first pass: every Optional annotation on the class and its methods */
    private static final class Collector extends ClassVisitor {
        final List<String[]> interfaces = new ArrayList<>();   // iface, modid, striprefs
        final List<String[]> methods = new ArrayList<>();      // name, desc, modid

        Collector() { super(API); }

        private AnnotationVisitor iface() {
            final String[] v = {null, null, "true"};
            interfaces.add(v);
            return new AnnotationVisitor(API) {
                @Override public void visit(String name, Object value) {
                    if ("iface".equals(name)) v[0] = String.valueOf(value);
                    else if ("modid".equals(name)) v[1] = String.valueOf(value);
                    else if ("striprefs".equals(name)) v[2] = String.valueOf(value);
                }
            };
        }

        @Override
        public AnnotationVisitor visitAnnotation(String desc, boolean visible) {
            if (IFACE.equals(desc)) return iface();
            if (IFACE_LIST.equals(desc)) {
                return new AnnotationVisitor(API) {
                    @Override public AnnotationVisitor visitArray(String name) {
                        return new AnnotationVisitor(API) {
                            @Override public AnnotationVisitor visitAnnotation(String n, String d) { return IFACE.equals(d) ? iface() : null; }
                        };
                    }
                };
            }
            return null;
        }

        @Override
        public MethodVisitor visitMethod(int access, final String name, final String desc, String signature, String[] exceptions) {
            return new MethodVisitor(API) {
                @Override public AnnotationVisitor visitAnnotation(String d, boolean visible) {
                    if (!METHOD.equals(d)) return null;
                    final String[] v = {name, desc, null};
                    methods.add(v);
                    return new AnnotationVisitor(API) {
                        @Override public void visit(String n, Object value) { if ("modid".equals(n)) v[2] = String.valueOf(value); }
                    };
                }
            };
        }
    }

    /** the second pass: the class without them */
    private static final class Stripper extends ClassVisitor {
        private final Set<String> strip, stripRefs, methods;

        Stripper(ClassVisitor cv, Set<String> strip, Set<String> stripRefs, Set<String> methods) {
            super(API, cv);
            this.strip = strip; this.stripRefs = stripRefs; this.methods = methods;
        }

        @Override
        public void visit(int version, int access, String name, String signature, String superName, String[] interfaces) {
            List<String> kept = new ArrayList<>();
            if (interfaces != null) for (String i : interfaces) if (!strip.contains(i)) kept.add(i);
            if (signature != null) for (String s : strip) if (signature.contains("L" + s + ";") || signature.contains("L" + s + "<")) { signature = null; break; }
            super.visit(version, access, name, signature, superName, kept.toArray(new String[0]));
        }

        @Override
        public MethodVisitor visitMethod(int access, String name, String desc, String signature, String[] exceptions) {
            if (methods.contains(name + desc)) return null;
            for (String s : stripRefs) if (desc.contains("L" + s + ";")) return null;
            return super.visitMethod(access, name, desc, signature, exceptions);
        }
    }
}

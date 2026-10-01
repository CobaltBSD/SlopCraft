/* ClassRemapper for Java 8's copy of ASM - compiled only when the build runs on a Java 8 JDK (java/Makefile).
 *
 * The ASM inside the JDK (jdk.internal.org.objectweb.asm) is 5.0 in Java 8 and 8 or newer from Java 9 on. The build
 * tools (ShimGen) and the coremods' ASM (AsmFromJdk) use ASM's ClassRemapper, which ASM added after 5.0; Java 8's
 * commons package has only RemappingClassAdapter, whose method adapter renumbers local variables (it is a
 * LocalVariablesSorter) and so changes the bytecode it renames. This is ClassRemapper written against ASM 5.0's API,
 * in ASM's own package so the tools' "new ClassRemapper(cv, remapper)" means the same on every JDK; it renames
 * exactly what the newer ClassRemapper renames and leaves everything else as it was. Its companions are
 * MethodRemapper, FieldRemapper and AnnotationRemapper beside it. On Java 9 and newer the JDK's own are used and
 * these files are not compiled. */
package jdk.internal.org.objectweb.asm.commons;

import jdk.internal.org.objectweb.asm.AnnotationVisitor;
import jdk.internal.org.objectweb.asm.ClassVisitor;
import jdk.internal.org.objectweb.asm.FieldVisitor;
import jdk.internal.org.objectweb.asm.MethodVisitor;
import jdk.internal.org.objectweb.asm.Opcodes;
import jdk.internal.org.objectweb.asm.TypePath;

public class ClassRemapper extends ClassVisitor {
    protected final Remapper remapper;
    protected String className;

    public ClassRemapper(ClassVisitor cv, Remapper remapper) {
        this(Opcodes.ASM5, cv, remapper);
    }

    protected ClassRemapper(int api, ClassVisitor cv, Remapper remapper) {
        super(api, cv);
        this.remapper = remapper;
    }

    @Override
    public void visit(int version, int access, String name, String signature, String superName, String[] interfaces) {
        this.className = name;
        super.visit(version, access, remapper.mapType(name), remapper.mapSignature(signature, false),
                    remapper.mapType(superName), interfaces == null ? null : remapper.mapTypes(interfaces));
    }

    @Override
    public AnnotationVisitor visitAnnotation(String desc, boolean visible) {
        AnnotationVisitor av = super.visitAnnotation(remapper.mapDesc(desc), visible);
        return av == null ? null : createAnnotationRemapper(av);
    }

    @Override
    public AnnotationVisitor visitTypeAnnotation(int typeRef, TypePath typePath, String desc, boolean visible) {
        AnnotationVisitor av = super.visitTypeAnnotation(typeRef, typePath, remapper.mapDesc(desc), visible);
        return av == null ? null : createAnnotationRemapper(av);
    }

    @Override
    public FieldVisitor visitField(int access, String name, String desc, String signature, Object value) {
        FieldVisitor fv = super.visitField(access, remapper.mapFieldName(className, name, desc), remapper.mapDesc(desc),
                                           remapper.mapSignature(signature, true), value == null ? null : remapper.mapValue(value));
        return fv == null ? null : createFieldRemapper(fv);
    }

    @Override
    public MethodVisitor visitMethod(int access, String name, String desc, String signature, String[] exceptions) {
        String newDesc = remapper.mapMethodDesc(desc);
        MethodVisitor mv = super.visitMethod(access, remapper.mapMethodName(className, name, desc), newDesc,
                                             remapper.mapSignature(signature, false),
                                             exceptions == null ? null : remapper.mapTypes(exceptions));
        return mv == null ? null : createMethodRemapper(mv);
    }

    @Override
    public void visitInnerClass(String name, String outerName, String innerName, int access) {
        super.visitInnerClass(remapper.mapType(name), outerName == null ? null : remapper.mapType(outerName),
                              innerName == null ? null : mapInnerClassName(remapper, name, innerName), access);
    }

    @Override
    public void visitOuterClass(String owner, String name, String desc) {
        super.visitOuterClass(remapper.mapType(owner), name == null ? null : remapper.mapMethodName(owner, name, desc),
                              desc == null ? null : remapper.mapMethodDesc(desc));
    }

    /* Remapper.mapInnerClassName, which ASM 5.0's Remapper does not have: the simple name of the renamed class */
    static String mapInnerClassName(Remapper remapper, String name, String innerName) {
        String renamed = remapper.mapType(name);
        if (!renamed.contains("$")) return innerName;
        int i = renamed.lastIndexOf('$') + 1;
        while (i < renamed.length() && Character.isDigit(renamed.charAt(i))) i++;
        return renamed.substring(i);
    }

    protected FieldVisitor createFieldRemapper(FieldVisitor fv) {
        return new FieldRemapper(api, fv, remapper);
    }

    protected MethodVisitor createMethodRemapper(MethodVisitor mv) {
        return new MethodRemapper(api, mv, remapper);
    }

    protected AnnotationVisitor createAnnotationRemapper(AnnotationVisitor av) {
        return new AnnotationRemapper(api, av, remapper);
    }
}

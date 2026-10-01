/* AnnotationRemapper for Java 8's copy of ASM (5.0): see ClassRemapper.java beside it. */
package jdk.internal.org.objectweb.asm.commons;

import jdk.internal.org.objectweb.asm.AnnotationVisitor;
import jdk.internal.org.objectweb.asm.Opcodes;

public class AnnotationRemapper extends AnnotationVisitor {
    protected final Remapper remapper;

    public AnnotationRemapper(AnnotationVisitor av, Remapper remapper) {
        this(Opcodes.ASM5, av, remapper);
    }

    protected AnnotationRemapper(int api, AnnotationVisitor av, Remapper remapper) {
        super(api, av);
        this.remapper = remapper;
    }

    @Override
    public void visit(String name, Object value) {
        super.visit(name, remapper.mapValue(value));
    }

    @Override
    public void visitEnum(String name, String desc, String value) {
        super.visitEnum(name, remapper.mapDesc(desc), value);
    }

    @Override
    public AnnotationVisitor visitAnnotation(String name, String desc) {
        AnnotationVisitor v = super.visitAnnotation(name, remapper.mapDesc(desc));
        return v == null ? null : (v == av ? this : new AnnotationRemapper(api, v, remapper));
    }

    @Override
    public AnnotationVisitor visitArray(String name) {
        AnnotationVisitor v = super.visitArray(name);
        return v == null ? null : (v == av ? this : new AnnotationRemapper(api, v, remapper));
    }
}

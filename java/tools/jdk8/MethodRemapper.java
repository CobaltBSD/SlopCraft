/* MethodRemapper for Java 8's copy of ASM (5.0): see ClassRemapper.java beside it. Unlike ASM 5.0's
 * RemappingMethodAdapter it renames and nothing else: local variables keep their slots and frames stay as they were
 * read, so it needs no ClassReader.EXPAND_FRAMES. */
package jdk.internal.org.objectweb.asm.commons;

import jdk.internal.org.objectweb.asm.AnnotationVisitor;
import jdk.internal.org.objectweb.asm.Handle;
import jdk.internal.org.objectweb.asm.Label;
import jdk.internal.org.objectweb.asm.MethodVisitor;
import jdk.internal.org.objectweb.asm.Opcodes;
import jdk.internal.org.objectweb.asm.TypePath;

public class MethodRemapper extends MethodVisitor {
    protected final Remapper remapper;

    public MethodRemapper(MethodVisitor mv, Remapper remapper) {
        this(Opcodes.ASM5, mv, remapper);
    }

    protected MethodRemapper(int api, MethodVisitor mv, Remapper remapper) {
        super(api, mv);
        this.remapper = remapper;
    }

    private AnnotationVisitor wrap(AnnotationVisitor av) {
        return av == null ? null : new AnnotationRemapper(api, av, remapper);
    }

    @Override
    public AnnotationVisitor visitAnnotationDefault() {
        return wrap(super.visitAnnotationDefault());
    }

    @Override
    public AnnotationVisitor visitAnnotation(String desc, boolean visible) {
        return wrap(super.visitAnnotation(remapper.mapDesc(desc), visible));
    }

    @Override
    public AnnotationVisitor visitTypeAnnotation(int typeRef, TypePath typePath, String desc, boolean visible) {
        return wrap(super.visitTypeAnnotation(typeRef, typePath, remapper.mapDesc(desc), visible));
    }

    @Override
    public AnnotationVisitor visitParameterAnnotation(int parameter, String desc, boolean visible) {
        return wrap(super.visitParameterAnnotation(parameter, remapper.mapDesc(desc), visible));
    }

    @Override
    public void visitFrame(int type, int nLocal, Object[] local, int nStack, Object[] stack) {
        super.visitFrame(type, nLocal, remapFrameTypes(nLocal, local), nStack, remapFrameTypes(nStack, stack));
    }

    private Object[] remapFrameTypes(int n, Object[] types) {
        if (types == null) return null;
        Object[] out = null;
        for (int i = 0; i < n; i++) {
            if (types[i] instanceof String) {
                if (out == null) {
                    out = new Object[n];
                    System.arraycopy(types, 0, out, 0, n);
                }
                out[i] = remapper.mapType((String) types[i]);
            }
        }
        return out == null ? types : out;
    }

    @Override
    public void visitFieldInsn(int opcode, String owner, String name, String desc) {
        super.visitFieldInsn(opcode, remapper.mapType(owner), remapper.mapFieldName(owner, name, desc), remapper.mapDesc(desc));
    }

    @Override
    public void visitMethodInsn(int opcode, String owner, String name, String desc, boolean itf) {
        super.visitMethodInsn(opcode, remapper.mapType(owner), remapper.mapMethodName(owner, name, desc),
                              remapper.mapMethodDesc(desc), itf);
    }

    @Override
    public void visitInvokeDynamicInsn(String name, String desc, Handle bsm, Object... bsmArgs) {
        Object[] args = new Object[bsmArgs.length];
        for (int i = 0; i < bsmArgs.length; i++) args[i] = remapper.mapValue(bsmArgs[i]);
        super.visitInvokeDynamicInsn(remapper.mapInvokeDynamicMethodName(name, desc), remapper.mapMethodDesc(desc),
                                     (Handle) remapper.mapValue(bsm), args);
    }

    @Override
    public void visitTypeInsn(int opcode, String type) {
        super.visitTypeInsn(opcode, remapper.mapType(type));
    }

    @Override
    public void visitLdcInsn(Object cst) {
        super.visitLdcInsn(remapper.mapValue(cst));
    }

    @Override
    public void visitMultiANewArrayInsn(String desc, int dims) {
        super.visitMultiANewArrayInsn(remapper.mapDesc(desc), dims);
    }

    @Override
    public AnnotationVisitor visitInsnAnnotation(int typeRef, TypePath typePath, String desc, boolean visible) {
        return wrap(super.visitInsnAnnotation(typeRef, typePath, remapper.mapDesc(desc), visible));
    }

    @Override
    public void visitTryCatchBlock(Label start, Label end, Label handler, String type) {
        super.visitTryCatchBlock(start, end, handler, type == null ? null : remapper.mapType(type));
    }

    @Override
    public AnnotationVisitor visitTryCatchAnnotation(int typeRef, TypePath typePath, String desc, boolean visible) {
        return wrap(super.visitTryCatchAnnotation(typeRef, typePath, remapper.mapDesc(desc), visible));
    }

    @Override
    public void visitLocalVariable(String name, String desc, String signature, Label start, Label end, int index) {
        super.visitLocalVariable(name, remapper.mapDesc(desc), remapper.mapSignature(signature, true), start, end, index);
    }

    @Override
    public AnnotationVisitor visitLocalVariableAnnotation(int typeRef, TypePath typePath, Label[] start, Label[] end,
                                                          int[] index, String desc, boolean visible) {
        return wrap(super.visitLocalVariableAnnotation(typeRef, typePath, start, end, index, remapper.mapDesc(desc), visible));
    }
}

package com.example.coretest;

import net.minecraft.launchwrapper.IClassTransformer;

import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.tree.ClassNode;
import org.objectweb.asm.tree.InsnList;
import org.objectweb.asm.tree.InsnNode;
import org.objectweb.asm.tree.MethodNode;

/** rewrites CoreTest.patched() to return true, with the tree API, and counts the game's classes going past */
public class Transformer implements IClassTransformer {
    static int vanillaSeen;

    @Override
    public byte[] transform(String name, String transformedName, byte[] basicClass) {
        if (basicClass == null) return null;
        if (transformedName.startsWith("net.minecraft.")) vanillaSeen++;
        if (!"com.example.coretest.CoreTest".equals(transformedName)) return basicClass;
        ClassNode node = new ClassNode();
        new ClassReader(basicClass).accept(node, 0);
        for (MethodNode m : node.methods) {
            if (!m.name.equals("patched") || !m.desc.equals("()Z")) continue;
            InsnList body = new InsnList();
            body.add(new InsnNode(Opcodes.ICONST_1));
            body.add(new InsnNode(Opcodes.IRETURN));
            m.instructions = body;
            m.tryCatchBlocks.clear();
            m.localVariables = null;
        }
        ClassWriter w = new ClassWriter(ClassWriter.COMPUTE_MAXS);
        node.accept(w);
        return w.toByteArray();
    }
}

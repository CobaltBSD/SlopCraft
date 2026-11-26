/* LoaderCompat - the layer's adaptation of what Forge 1.12 mods take for granted about their class loader, applied
 * to classes as they are defined (LaunchClassLoader.sc_registerAlwaysTransformer: unlike a coremod's transformer it
 * also sees the classes a mod or Mixin excludes from transformation):
 *
 * MIXIN'S CLASS LOADER CHECK. Under LaunchWrapper the packages Mixin excludes are loaded by the parent of the game
 * class loader - the JVM's application loader, which defined LaunchWrapper's Launch - and Mixin's LaunchWrapper
 * service checks, as its environment starts, that it was loaded there (MixinServiceLaunchWrapper.checkEnv:
 * "Attempted to init the mixin environment in the wrong classloader"). Here the game class loader is the
 * application's loader, and an excluded class is defined by it untransformed (LaunchClassLoader.findClass), once:
 * the jars that bring Mixin are only on it. That is the loader with every other class of the game, which is what
 * the check is there to ensure, so the check is taken out; nothing else of Mixin's is changed. */
package slopcraft.forge;

import net.minecraft.launchwrapper.IClassTransformer;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.tree.ClassNode;
import org.objectweb.asm.tree.InsnList;
import org.objectweb.asm.tree.InsnNode;
import org.objectweb.asm.tree.MethodNode;

public final class LoaderCompat implements IClassTransformer {
    @Override
    public byte[] transform(String name, String transformedName, byte[] basicClass) {
        if (basicClass == null || transformedName == null) return basicClass;
        if (transformedName.startsWith("java.") || transformedName.startsWith("jdk.") || transformedName.startsWith("sun.")
            || transformedName.startsWith("slopcraft.") || transformedName.startsWith("net.minecraft.launchwrapper.")) return basicClass;
        boolean mixin = transformedName.startsWith("org.spongepowered.asm.service.") && transformedName.endsWith("MixinServiceLaunchWrapper");
        if (!mixin) return basicClass;
        try {
            ClassNode cn = new ClassNode();
            new ClassReader(basicClass).accept(cn, 0);
            boolean changed = false;
            for (MethodNode mn : cn.methods) {
                if (mn.instructions == null) continue;
                if (mn.name.equals("checkEnv") && mn.desc.equals("(Ljava/lang/Object;)V")) {
                    InsnList l = new InsnList();
                    l.add(new InsnNode(Opcodes.RETURN));
                    mn.instructions = l;
                    mn.tryCatchBlocks.clear();
                    if (mn.localVariables != null) mn.localVariables.clear();
                    changed = true;
                    Host.log(0, "forge: Mixin's class loader check (" + transformedName + ".checkEnv) does not apply under this class loader");
                }
            }
            if (!changed) return basicClass;
            ClassWriter cw = new ClassWriter(ClassWriter.COMPUTE_MAXS);
            cn.accept(cw);
            return cw.toByteArray();
        } catch (Throwable t) {
            Host.log(1, "forge: could not adapt " + transformedName + ": " + t);
            return basicClass;
        }
    }
}

/* LoaderCompat - the layer's adaptations of what Forge 1.12 mods take for granted about their JVM and class loader,
 * applied to classes as they are defined (LaunchClassLoader.sc_registerAlwaysTransformer: unlike a coremod's
 * transformer it also sees the classes a mod or Mixin excludes from transformation). Two of them:
 *
 * MIXIN'S CLASS LOADER CHECK. Under LaunchWrapper the packages Mixin excludes are loaded by the parent of the game
 * class loader - the JVM's application loader, which defined LaunchWrapper's Launch - and Mixin's LaunchWrapper
 * service checks, as its environment starts, that it was loaded there (MixinServiceLaunchWrapper.checkEnv:
 * "Attempted to init the mixin environment in the wrong classloader"). Here the game class loader is the
 * application's loader, and an excluded class is defined by it untransformed (LaunchClassLoader.findClass), once:
 * the jars that bring Mixin are only on it. That is the loader with every other class of the game, which is what
 * the check is there to ensure, so the check is taken out; nothing else of Mixin's is changed.
 *
 * JAVA 8'S Field.modifiers. Forge 1.12's mods were written for Java 8, where a mod that sets a static final field
 * (a vanilla constant it overrides, a registry entry it replaces: Quark, Biomes O' Plenty, MixinBooter itself) takes
 * the final off through Field.class.getDeclaredField("modifiers"). Java 12 and later hide that field from
 * getDeclaredField. A class that asks for it has its Class.getDeclaredField calls go through
 * Java8Reflect.getDeclaredField, which finds it where the JDK still keeps it (Class.getDeclaredFields0), so the
 * mod's own next steps - setInt the modifiers, set the field - work as they did. The same for
 * AccessibleObject.class's "override", which a library sets through Unsafe to call the JDK's internals (TypeTools,
 * which reads a lambda's types from its constant pool: CQEngine's attributes in Valkyrien Skies). */
package slopcraft.forge;

import java.nio.charset.StandardCharsets;

import net.minecraft.launchwrapper.IClassTransformer;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.tree.AbstractInsnNode;
import org.objectweb.asm.tree.ClassNode;
import org.objectweb.asm.tree.InsnList;
import org.objectweb.asm.tree.InsnNode;
import org.objectweb.asm.tree.MethodInsnNode;
import org.objectweb.asm.tree.MethodNode;

public final class LoaderCompat implements IClassTransformer {
    private static final boolean MODERN_JAVA = !System.getProperty("java.specification.version", "1.8").startsWith("1.");

    @Override
    public byte[] transform(String name, String transformedName, byte[] basicClass) {
        if (basicClass == null || transformedName == null) return basicClass;
        if (transformedName.startsWith("java.") || transformedName.startsWith("jdk.") || transformedName.startsWith("sun.")
            || transformedName.startsWith("slopcraft.") || transformedName.startsWith("net.minecraft.launchwrapper.")) return basicClass;
        boolean mixin = transformedName.startsWith("org.spongepowered.asm.service.") && transformedName.endsWith("MixinServiceLaunchWrapper");
        boolean modifiers = MODERN_JAVA && (contains(basicClass, "modifiers") || contains(basicClass, "override"))
                            && contains(basicClass, "getDeclaredField");
        if (!mixin && !modifiers) return basicClass;
        try {
            ClassNode cn = new ClassNode();
            new ClassReader(basicClass).accept(cn, 0);
            boolean changed = false;
            for (MethodNode mn : cn.methods) {
                if (mn.instructions == null) continue;
                if (mixin && mn.name.equals("checkEnv") && mn.desc.equals("(Ljava/lang/Object;)V")) {
                    InsnList l = new InsnList();
                    l.add(new InsnNode(Opcodes.RETURN));
                    mn.instructions = l;
                    mn.tryCatchBlocks.clear();
                    if (mn.localVariables != null) mn.localVariables.clear();
                    changed = true;
                    Host.log(0, "forge: Mixin's class loader check (" + transformedName + ".checkEnv) does not apply under this class loader");
                    continue;
                }
                if (!modifiers) continue;
                for (AbstractInsnNode in : mn.instructions.toArray()) {
                    if (in.getOpcode() != Opcodes.INVOKEVIRTUAL) continue;
                    MethodInsnNode mi = (MethodInsnNode) in;
                    if (!mi.owner.equals("java/lang/Class") || !mi.name.equals("getDeclaredField")
                        || !mi.desc.equals("(Ljava/lang/String;)Ljava/lang/reflect/Field;")) continue;
                    mn.instructions.set(mi, new MethodInsnNode(Opcodes.INVOKESTATIC, "slopcraft/forge/Java8Reflect", "getDeclaredField",
                                                               "(Ljava/lang/Class;Ljava/lang/String;)Ljava/lang/reflect/Field;", false));
                    changed = true;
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

    /** whether the class file's bytes hold the UTF-8 string anywhere (its constant pool), before parsing it */
    private static boolean contains(byte[] hay, String s) {
        byte[] needle = s.getBytes(StandardCharsets.UTF_8);
        outer:
        for (int i = 0, n = hay.length - needle.length; i <= n; i++) {
            for (int j = 0; j < needle.length; j++) if (hay[i + j] != needle[j]) continue outer;
            return true;
        }
        return false;
    }
}

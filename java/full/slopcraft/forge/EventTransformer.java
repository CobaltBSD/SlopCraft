/* EventTransformer - the part of Forge's EventSubscriptionTransformer the layer needs.
 *
 * Forge's Event answers isCancelable() and hasResult() with false; the true comes from that transformer, which gives
 * every class annotated @Cancelable (or @Event.HasResult) an override returning true as the class loads. The event
 * classes run here as Forge's real bytecode, so without it no event was cancellable at all: a handler's setCanceled
 * threw (and the mod was disabled for it), a Forge mod could not veto a block break, a command or a chat message,
 * and one a Lua mod had cancelled could not reach its receiveCanceled handlers as cancelled.
 *
 * It is one of the game class loader's transformers (net.minecraft.launchwrapper.LaunchClassLoader), registered by
 * src/forge/forge_main.c before the layer loads any of its own classes, so before any event class is defined. A
 * class whose constant pool names neither annotation is passed through without being parsed. */
package slopcraft.forge;

import java.nio.charset.StandardCharsets;

import net.minecraft.launchwrapper.IClassTransformer;
import org.objectweb.asm.AnnotationVisitor;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;

public final class EventTransformer implements IClassTransformer {
    private static final String CANCELABLE = "Lnet/minecraftforge/fml/common/eventhandler/Cancelable;";
    private static final String HAS_RESULT = "Lnet/minecraftforge/fml/common/eventhandler/Event$HasResult;";
    private static final byte[] CANCELABLE_B = CANCELABLE.getBytes(StandardCharsets.UTF_8);
    private static final byte[] HAS_RESULT_B = HAS_RESULT.getBytes(StandardCharsets.UTF_8);
    private static final int API = Opcodes.ASM9;

    @Override
    public byte[] transform(String name, String transformedName, byte[] basicClass) {
        if (basicClass == null || !(contains(basicClass, CANCELABLE_B) || contains(basicClass, HAS_RESULT_B))) return basicClass;
        ClassReader cr = new ClassReader(basicClass);
        Scan s = new Scan();
        cr.accept(s, ClassReader.SKIP_CODE | ClassReader.SKIP_DEBUG | ClassReader.SKIP_FRAMES);
        final boolean cancel = s.cancelable && !s.hasIsCancelable, result = s.hasResult && !s.hasHasResult;
        if (!cancel && !result) return basicClass;
        ClassWriter cw = new ClassWriter(cr, 0);
        cr.accept(new ClassVisitor(API, cw) {
            @Override public void visitEnd() {
                if (cancel) answerTrue(cv, "isCancelable");
                if (result) answerTrue(cv, "hasResult");
                super.visitEnd();
            }
        }, 0);
        return cw.toByteArray();
    }

    /** public boolean <name>() { return true; } */
    private static void answerTrue(ClassVisitor cv, String name) {
        MethodVisitor mv = cv.visitMethod(Opcodes.ACC_PUBLIC, name, "()Z", null, null);
        mv.visitCode();
        mv.visitInsn(Opcodes.ICONST_1);
        mv.visitInsn(Opcodes.IRETURN);
        mv.visitMaxs(1, 1);
        mv.visitEnd();
    }

    /** the class's own annotations, and whether it declares either method itself */
    private static final class Scan extends ClassVisitor {
        boolean cancelable, hasResult, hasIsCancelable, hasHasResult;

        Scan() { super(API); }

        @Override public AnnotationVisitor visitAnnotation(String desc, boolean visible) {
            if (CANCELABLE.equals(desc)) cancelable = true;
            if (HAS_RESULT.equals(desc)) hasResult = true;
            return null;
        }

        @Override public MethodVisitor visitMethod(int access, String name, String desc, String signature, String[] exceptions) {
            if ("()Z".equals(desc) && "isCancelable".equals(name)) hasIsCancelable = true;
            if ("()Z".equals(desc) && "hasResult".equals(name)) hasHasResult = true;
            return null;
        }
    }

    private static boolean contains(byte[] hay, byte[] needle) {
        outer:
        for (int i = 0, n = hay.length - needle.length; i <= n; i++) {
            for (int k = 0; k < needle.length; k++) if (hay[i + k] != needle[k]) continue outer;
            return true;
        }
        return false;
    }
}

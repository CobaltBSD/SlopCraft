/* GenGlNatives - writes src/forge/forge_gl_natives.inc, the native half of LWJGL 2's OpenGL classes for the Forge
 * layer.
 *
 * LWJGL 2's GL classes are plain Java over one native method per GL function - nglTexImage2D(target, ..., long pixels,
 * long function_pointer) - which LWJGL's own library implements by calling the function pointer its
 * ContextCapabilities looked up. The engine has the GL context, and LWJGL's library is not here, so the engine
 * implements those natives itself: one C function per distinct JNI signature that casts the pointer to the GL
 * function's type and calls it (the arguments are Java's primitives: int, float, double, boolean, byte, short, and
 * long for both a pointer and a 64-bit integer, which a 64-bit ABI passes alike), and a table of every such native to
 * register (slopcraft.forge.client.GLBridge, forge_ext.c n_glb_register).
 *
 * Every GL class is here - the core versions GL11 to GL45 and every extension's class (ARB..., EXT..., NV..., AMD...):
 * a mod's call reaches the driver's entry point when the engine's context has it, and LWJGL's own Java throws
 * "Function is not supported" when it does not, as on a card without it (org.lwjgl.opengl.ContextCapabilities is
 * LWJGL's own, over the engine's entry points: java/full/org/lwjgl/opengl/GLContext.java). The natives that hand back
 * memory are written as LWJGL's library writes them:
 *   - a buffer mapping (glMapBuffer, glMapBufferRange, glMapNamedBuffer...: ..., long result_size or the range's
 *     length, ByteBuffer old_buffer, long function_pointer) is a direct ByteBuffer over the mapped memory - the old
 *     buffer again when it is the same memory;
 *   - a pointer query (glGetBufferPointerv, glGetPointerv, glGetVertexAttribPointerv...: ..., long result_size, long
 *     function_pointer) is a direct ByteBuffer of result_size bytes over the pointer GL writes back.
 * Not one GL call over the same arguments, and so written by hand in forge_ext.c as LWJGL's library has them: the
 * calls whose strings LWJGL's Java hands over as one buffer and its library makes GL's array of pointers of
 * (glShaderSource and its ARB form - one string, or several one after another with their lengths -,
 * glTransformFeedbackVaryings, glGetUniformIndices, glCreateShaderProgramv, glCompileShaderIncludeARB), and
 * glCreateShaderProgramv's array of buffers (BY_HAND below); and (r4) INTEL_map_texture's mapping, whose length is
 * not the argument the MAP trampoline looks for, NV_vertex_array_range's allocator, which is the window system's
 * (wglAllocateMemoryNV / glXAllocateMemoryNV under the platform's name), and NVVideoCaptureUtil's calls, which take
 * LWJGL's peer info and are the window system's too (the layer's NVVideoCaptureUtil stand-in hands them none, and
 * forge_ext.c asks WGL or GLX for the context's device context or display). Nothing is left out.
 *
 * The output is checked in; this runs only when the LWJGL version changes:
 *
 *   javac --add-exports java.base/jdk.internal.org.objectweb.asm=ALL-UNNAMED \
 *         --add-exports java.base/jdk.internal.org.objectweb.asm.tree=ALL-UNNAMED -d build/tmp java/tools/GenGlNatives.java
 *   java  --add-exports java.base/jdk.internal.org.objectweb.asm=ALL-UNNAMED \
 *         --add-exports java.base/jdk.internal.org.objectweb.asm.tree=ALL-UNNAMED -cp build/tmp GenGlNatives \
 *         libraries/org/lwjgl/lwjgl/lwjgl/2.9.4-nightly-20150209/lwjgl-2.9.4-nightly-20150209.jar src/forge/forge_gl_natives.inc
 */

import jdk.internal.org.objectweb.asm.ClassReader;
import jdk.internal.org.objectweb.asm.Opcodes;
import jdk.internal.org.objectweb.asm.Type;
import jdk.internal.org.objectweb.asm.tree.ClassNode;
import jdk.internal.org.objectweb.asm.tree.MethodNode;

import java.io.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.util.*;
import java.util.zip.*;

public class GenGlNatives {
    /* the natives forge_ext.c writes by hand (FORGE_GL_NATIVES_BY_HAND): GL's array of strings made of LWJGL's buffer */
    static final Set<String> BY_HAND = new HashSet<>(Arrays.asList(
        "nglShaderSource", "nglShaderSource3", "nglShaderSourceARB", "nglShaderSourceARB3", "nglTransformFeedbackVaryings",
        "nglTransformFeedbackVaryingsEXT", "nglGetUniformIndices", "nglCreateShaderProgramv", "nglCreateShaderProgramv2",
        "nglCreateShaderProgramv3", "nglCompileShaderIncludeARB", "nglCompileShaderIncludeARB2",
        "nglMapTexture2DINTEL", "nglAllocateMemoryNV", "nglBindVideoCaptureDeviceNV", "nglLockVideoCaptureDeviceNV",
        "nglReleaseVideoCaptureDeviceNV"));

    /* the three kinds of trampoline */
    static final int PLAIN = 0, MAP = 1, POINTER = 2;

    public static void main(String[] args) throws IOException {
        Map<String, Integer> sigIds = new LinkedHashMap<>();
        List<String[]> table = new ArrayList<>();       // class, name, desc, trampoline
        Set<String> classes = new TreeSet<>();
        List<String> skipped = new ArrayList<>();
        try (ZipFile z = new ZipFile(args[0])) {
            List<String> names = new ArrayList<>();
            for (Enumeration<? extends ZipEntry> en = z.entries(); en.hasMoreElements(); ) names.add(en.nextElement().getName());
            Collections.sort(names);
            for (String e : names) {
                if (!e.matches("org/lwjgl/opengl/[^/$]+\\.class")) continue;
                ClassNode cn = new ClassNode();
                try (InputStream in = z.getInputStream(z.getEntry(e))) { new ClassReader(in).accept(cn, ClassReader.SKIP_CODE); }
                for (MethodNode m : cn.methods) {
                    if ((m.access & Opcodes.ACC_NATIVE) == 0) continue;
                    Type[] at = Type.getArgumentTypes(m.desc);
                    // a GL function: ngl..., static, its last argument the function pointer
                    if (!m.name.startsWith("ngl") || (m.access & Opcodes.ACC_STATIC) == 0 || at.length == 0
                        || at[at.length - 1].getSort() != Type.LONG) continue;
                    if (BY_HAND.contains(m.name)) continue;
                    int kind = kind(m.name, m.desc);
                    if (kind < 0) { skipped.add(cn.name.substring(cn.name.lastIndexOf('/') + 1) + "." + m.name); continue; }
                    String key = kind + ":" + (kind == MAP && m.name.contains("Range") ? "R" : "") + m.desc;
                    Integer id = sigIds.get(key);
                    if (id == null) { id = sigIds.size(); sigIds.put(key, id); }
                    table.add(new String[] {cn.name, m.name, m.desc, "gln_" + id});
                    classes.add(cn.name);
                }
            }
        }
        StringBuilder o = new StringBuilder();
        o.append("/* GENERATED by java/tools/GenGlNatives.java from LWJGL 2.9.4's org.lwjgl.opengl - do not edit; see the tool.\n");
        o.append(" * " + table.size() + " GL natives over " + sigIds.size() + " signatures, in " + classes.size() + " classes ("
                 + skipped.size() + " left out: " + String.join(", ", skipped) + ").\n * Included by forge_ext.c. */\n\n");
        for (Map.Entry<String, Integer> e : sigIds.entrySet()) {
            String k = e.getKey();
            int kind = k.charAt(0) - '0';
            boolean range = k.charAt(2) == 'R';
            String desc = k.substring(range ? 3 : 2);
            o.append(kind == PLAIN ? trampoline(desc, e.getValue()) : kind == MAP ? mapper(desc, e.getValue(), range) : pointer(desc, e.getValue()));
        }
        o.append("\nstatic const ForgeGlNative FORGE_GL_NATIVES[] = {\n");
        for (String[] t : table)
            o.append("    {\"").append(t[0]).append("\", \"").append(t[1]).append("\", \"").append(t[2]).append("\", (void *)").append(t[3]).append("},\n");
        o.append("};\n");
        Files.write(Paths.get(args[1]), o.toString().getBytes(StandardCharsets.UTF_8));
        System.out.println(table.size() + " natives, " + sigIds.size() + " signatures, " + classes.size() + " classes, "
                           + skipped.size() + " left out: " + skipped);
    }

    static boolean primitive(Type t) { return t.getSort() != Type.OBJECT && t.getSort() != Type.ARRAY; }

    /* which trampoline a native takes, -1 for none */
    static int kind(String name, String desc) {
        Type[] at = Type.getArgumentTypes(desc);
        Type r = Type.getReturnType(desc);
        boolean allPrimitive = true;
        for (Type t : at) allPrimitive &= primitive(t);
        if (allPrimitive && (primitive(r) || r.getDescriptor().equals("Ljava/lang/String;")))
            return name.equals("nglAllocateMemoryNV") ? -1 : PLAIN;
        boolean bufferResult = r.getDescriptor().equals("Ljava/nio/ByteBuffer;") || r.getDescriptor().equals("Ljava/nio/Buffer;");
        if (!bufferResult || name.contains("INTEL") || name.equals("nglAllocateMemoryNV")) return -1;
        // ..., ByteBuffer old_buffer, long function_pointer: a mapping
        if (at.length >= 3 && at[at.length - 2].getDescriptor().equals("Ljava/nio/ByteBuffer;") && name.contains("Map")) {
            for (int i = 0; i < at.length - 2; i++) if (!primitive(at[i])) return -1;
            if (name.contains("Range")) return at.length >= 5 && at[2].getSort() == Type.LONG ? MAP : -1;
            return at[at.length - 3].getSort() == Type.LONG ? MAP : -1;
        }
        // ..., long result_size, long function_pointer: a pointer GL writes back
        if (allPrimitive && name.contains("Pointer") && at.length >= 2 && at[at.length - 2].getSort() == Type.LONG) return POINTER;
        return -1;
    }

    static String jni(Type t) {
        switch (t.getSort()) {
            case Type.INT: return "jint";
            case Type.BOOLEAN: return "jboolean";
            case Type.BYTE: return "jbyte";
            case Type.SHORT: return "jshort";
            case Type.CHAR: return "jchar";
            case Type.FLOAT: return "jfloat";
            case Type.DOUBLE: return "jdouble";
            case Type.LONG: return "jlong";
            case Type.VOID: return "void";
            default: return t.getDescriptor().equals("Ljava/lang/String;") ? "jstring" : "jobject";
        }
    }

    /* the GL function's own C type for an argument or result */
    static String gl(Type t) {
        switch (t.getSort()) {
            case Type.INT: return "GLint";
            case Type.BOOLEAN: return "GLboolean";
            case Type.BYTE: return "GLbyte";
            case Type.SHORT: return "GLshort";
            case Type.CHAR: return "GLushort";
            case Type.FLOAT: return "GLfloat";
            case Type.DOUBLE: return "GLdouble";
            case Type.LONG: return "int64_t";
            case Type.VOID: return "void";
            default: return "const GLubyte *";
        }
    }

    /* the JNI parameter list (env, class, a0 ... an) */
    static String params(Type[] at) {
        StringBuilder p = new StringBuilder("JNIEnv *env, jclass c");
        for (int i = 0; i < at.length; i++) p.append(", ").append(jni(at[i])).append(" a").append(i);
        return p.toString();
    }

    /* the GL call's C argument list and the function type's parameter list, over the arguments in use */
    static String[] call(Type[] at, boolean[] use, String extraArg, String extraType) {
        StringBuilder cargs = new StringBuilder(), ctypes = new StringBuilder();
        for (int i = 0; i < at.length; i++) {
            if (!use[i]) continue;
            if (cargs.length() > 0) { cargs.append(", "); ctypes.append(", "); }
            cargs.append("(").append(gl(at[i])).append(")a").append(i);
            ctypes.append(gl(at[i]));
        }
        if (extraArg != null) {
            if (cargs.length() > 0) { cargs.append(", "); ctypes.append(", "); }
            cargs.append(extraArg);
            ctypes.append(extraType);
        }
        if (ctypes.length() == 0) ctypes.append("void");
        return new String[] {cargs.toString(), ctypes.toString()};
    }

    static String trampoline(String desc, int id) {
        Type[] at = Type.getArgumentTypes(desc);
        Type r = Type.getReturnType(desc);
        boolean[] use = new boolean[at.length];
        Arrays.fill(use, true);
        use[at.length - 1] = false;                     // the function pointer
        String[] cc = call(at, use, null, null);
        String fp = "((" + gl(r) + " (APIENTRY *)(" + cc[1] + "))(intptr_t)a" + (at.length - 1) + ")";
        StringBuilder s = new StringBuilder();
        s.append("static ").append(jni(r)).append(" JNICALL gln_").append(id).append("(").append(params(at)).append(") {");
        if (r.getSort() == Type.VOID) s.append(" (void)env; (void)c; ").append(fp).append("(").append(cc[0]).append("); }\n");
        else if (r.getSort() == Type.OBJECT) {
            s.append(" (void)c; const GLubyte *s = ").append(fp).append("(").append(cc[0]).append(");");
            s.append(" return s ? (*env)->NewStringUTF(env, (const char *)s) : NULL; }\n");
        } else s.append(" (void)env; (void)c; return (").append(jni(r)).append(")").append(fp).append("(").append(cc[0]).append("); }\n");
        return s.toString();
    }

    /* a mapping: the memory GL hands back, as a direct buffer of the mapped size (the old buffer when it is the same) */
    static String mapper(String desc, int id, boolean range) {
        Type[] at = Type.getArgumentTypes(desc);
        int n = at.length, size = range ? 2 : n - 3;
        boolean[] use = new boolean[n];
        for (int i = 0; i < n - 2; i++) use[i] = range || i != size;
        String[] cc = call(at, use, null, null);
        String fp = "((void *(APIENTRY *)(" + cc[1] + "))(intptr_t)a" + (n - 1) + ")";
        return "static jobject JNICALL gln_" + id + "(" + params(at) + ") {"
             + " void *p = " + fp + "(" + cc[0] + "); (void)c;"
             + " if (!p) return NULL;"
             + " if (a" + (n - 2) + " && (*env)->GetDirectBufferAddress(env, a" + (n - 2) + ") == p && (*env)->GetDirectBufferCapacity(env, a"
             + (n - 2) + ") == (jlong)a" + size + ") return a" + (n - 2) + ";"
             + " return (*env)->NewDirectByteBuffer(env, p, (jlong)a" + size + "); }\n";
    }

    /* a pointer query: GL writes a pointer back through its last parameter; a direct buffer of result_size bytes over it */
    static String pointer(String desc, int id) {
        Type[] at = Type.getArgumentTypes(desc);
        int n = at.length;
        boolean[] use = new boolean[n];
        for (int i = 0; i < n - 2; i++) use[i] = true;
        String[] cc = call(at, use, "&p", "void **");
        String fp = "((void (APIENTRY *)(" + cc[1] + "))(intptr_t)a" + (n - 1) + ")";
        return "static jobject JNICALL gln_" + id + "(" + params(at) + ") {"
             + " void *p = NULL; (void)c; " + fp + "(" + cc[0] + ");"
             + " return p ? (*env)->NewDirectByteBuffer(env, p, (jlong)a" + (n - 2) + ") : NULL; }\n";
    }
}

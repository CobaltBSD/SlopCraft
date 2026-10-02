/* GLShaders - a mod's shader objects, made where the layer reports none.
 *
 * The layer reports no OpenGL 2.0 and no GL_ARB_shader_objects (GLInfo, ContextCapabilities: OpenGlHelper's
 * shadersSupported is false), so a mod that asks takes its fixed-function path. One that does not ask - Prefab's
 * structure preview, Twilight Forest's shader reload - makes its programs anyway. LWJGL would throw "Function is not
 * supported" there, as on a card without them, and the rest of what the mod was doing (its client pre-init) is lost
 * with it. So the shader-object calls of GL20, GL21, ARBShaderObjects and ARBVertexShader succeed instead
 * (java/tools/ShimGen.java, emitShaderObjects, makes those classes call this): a shader or program is a non-zero id,
 * compiling and linking succeed with empty logs, a uniform or attribute has a location, and setting one, using a
 * program or pointing a vertex attribute at data does nothing. What the mod draws then is drawn with the
 * fixed-function state it has - the shader's effect is simply not there. The rest of GL 2.0 (draw buffers, separate
 * stencil and blend equations) stays as LWJGL has it on a card without it. */
package slopcraft.forge.client;

import java.nio.ByteBuffer;
import java.nio.FloatBuffer;
import java.nio.IntBuffer;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.atomic.AtomicInteger;

public final class GLShaders {
    private GLShaders() {}

    private static final AtomicInteger NEXT = new AtomicInteger(1);
    private static final Set<Integer> LIVE = ConcurrentHashMap.newKeySet();
    private static final Map<String, Integer> LOCATIONS = new ConcurrentHashMap<>();
    private static final Map<Integer, AtomicInteger> NEXT_LOCATION = new ConcurrentHashMap<>();
    private static volatile int current;

    /** glCreateShader, glCreateProgram, glCreateShaderObjectARB, glCreateProgramObjectARB */
    public static int create() {
        int id = NEXT.getAndIncrement();
        LIVE.add(id);
        return id;
    }

    /** glDeleteShader, glDeleteProgram, glDeleteObjectARB */
    public static void delete(int id) {
        LIVE.remove(id);
        NEXT_LOCATION.remove(id);
        if (current == id) current = 0;
    }

    /** glIsShader, glIsProgram */
    public static boolean known(int id) { return id != 0 && LIVE.contains(id); }

    /** glUseProgram, glUseProgramObjectARB: the program in use, for glGetHandleARB; drawing stays fixed-function */
    public static void use(int id) { current = id; }
    public static int current() { return current; }

    /** glGetShaderi, glGetProgrami, glGetObjectParameteriARB: compiled, linked and valid; no log, no source */
    public static int param(int pname) {
        switch (pname) {
            case 0x8B81:                 // GL_COMPILE_STATUS (OBJECT_COMPILE_STATUS_ARB)
            case 0x8B82:                 // GL_LINK_STATUS
            case 0x8B83:                 // GL_VALIDATE_STATUS
                return 1;
            default:                     // the info log's and the source's length, counts, delete status: 0
                return 0;
        }
    }

    public static float paramf(int pname) { return param(pname); }

    /** the buffer forms: the value at the buffer's position */
    public static void param(int pname, IntBuffer out) { if (out != null && out.remaining() > 0) out.put(out.position(), param(pname)); }
    public static void param(int pname, FloatBuffer out) { if (out != null && out.remaining() > 0) out.put(out.position(), param(pname)); }

    /** glGetShaderInfoLog, glGetProgramInfoLog, glGetInfoLogARB, glGetShaderSource into buffers: nothing written,
     *  length 0 */
    public static void empty(IntBuffer length, ByteBuffer text) {
        if (length != null && length.remaining() > 0) length.put(length.position(), 0);
        if (text != null && text.remaining() > 0) text.put(text.position(), (byte) 0);
    }

    /** glGetAttachedShaders, glGetAttachedObjectsARB: none */
    public static void none(IntBuffer count) { if (count != null && count.remaining() > 0) count.put(count.position(), 0); }

    /** glGetUniformLocation, glGetAttribLocation: a location of its own per name and program, from 0 */
    public static int location(int program, Object name) {
        String n;
        if (name instanceof ByteBuffer) {
            ByteBuffer b = ((ByteBuffer) name).duplicate();
            StringBuilder sb = new StringBuilder();
            while (b.hasRemaining()) { byte c = b.get(); if (c == 0) break; sb.append((char) (c & 255)); }
            n = sb.toString();
        } else n = String.valueOf(name);
        return LOCATIONS.computeIfAbsent(program + "\u0000" + n,
                                         k -> NEXT_LOCATION.computeIfAbsent(program, p -> new AtomicInteger()).getAndIncrement());
    }
}

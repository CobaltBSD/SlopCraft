/* org.lwjgl.opengl.SCRaw - the Forge layer's way to LWJGL's own GL calls where its GL11 stands in for them.
 *
 * GL11.glTexImage2D and glTexSubImage2D call the layer's recorder (slopcraft.forge.client.GLTextures): a texture is
 * an engine texture of the mod's pixels. An image the engine's copy cannot hold - none at all (a framebuffer's colour
 * texture), a depth or float format, a mipmap level - is the driver's instead, and is made here exactly as LWJGL's
 * GL11 makes it: the same checks, the same native call (registered by the engine: src/forge/forge_gl_natives.inc) with
 * the function address LWJGL's ContextCapabilities found. The caller has synchronised with the drawing and bound
 * the texture (slopcraft.forge.client.GLBridge.sync). */
package org.lwjgl.opengl;

import java.nio.Buffer;

public final class SCRaw {
    private SCRaw() {}

    /** a buffer's address at its position, as LWJGL's MemoryUtil.getAddress gives it (0 for none) */
    private static long address(Buffer b) {
        if (b == null) return 0L;
        if (!b.isDirect()) throw new IllegalArgumentException(b.getClass().getSimpleName() + " is not direct");   // BufferChecks.checkDirect
        int shift = b instanceof java.nio.ByteBuffer ? 0
                  : b instanceof java.nio.ShortBuffer || b instanceof java.nio.CharBuffer ? 1
                  : b instanceof java.nio.IntBuffer || b instanceof java.nio.FloatBuffer ? 2 : 3;
        return org.lwjgl.MemoryUtil.getAddress0(b) + ((long) b.position() << shift);
    }

    /** GL11.glTexImage2D(target, level, internalformat, width, height, border, format, type, pixels) */
    public static void texImage2D(int target, int level, int internalformat, int width, int height, int border, int format, int type, Buffer pixels) {
        ContextCapabilities caps = GLContext.getCapabilities();
        long fp = caps.glTexImage2D;
        org.lwjgl.BufferChecks.checkFunctionAddress(fp);
        GLChecks.ensureUnpackPBOdisabled(caps);
        GL11.nglTexImage2D(target, level, internalformat, width, height, border, format, type, address(pixels), fp);
    }

    /** GL11.glTexSubImage2D(target, level, xoffset, yoffset, width, height, format, type, pixels) */
    public static void texSubImage2D(int target, int level, int xoffset, int yoffset, int width, int height, int format, int type, Buffer pixels) {
        ContextCapabilities caps = GLContext.getCapabilities();
        long fp = caps.glTexSubImage2D;
        org.lwjgl.BufferChecks.checkFunctionAddress(fp);
        GLChecks.ensureUnpackPBOdisabled(caps);
        GL11.nglTexSubImage2D(target, level, xoffset, yoffset, width, height, format, type, address(pixels), fp);
    }
}

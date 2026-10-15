/* GLTextures - a mod's own GL texture objects (GL11.glGenTextures, glBindTexture, glTexImage2D, glTexSubImage2D,
 * glDeleteTextures; java/tools/gen_gl11.py puts the calls here), and the texture each texture unit has bound.
 *
 * A texture id in this layer names an engine texture (AbstractTexture.sc_newId, TextureUtil): the replay of a mod's
 * drawing binds textures by name, and the engine draws them. So a texture made through GL is one of those - made by
 * TextureUtil.glGenTextures - and the engine's texture of that name is the GL texture object behind it (glName: what
 * a framebuffer attachment and the other GL calls that name a texture are given). Its contents come two ways:
 *   - pixels a mod passes in GL's formats (RGBA or BGRA bytes, packed ints, RGB, luminance, alpha) are turned into
 *     the ARGB TextureUtil keeps at the size the mod gave and handed to the engine as they change (a minimap's tiles,
 *     JourneyMap's and Xaero's): the engine's texture, which the engine can draw on any context;
 *   - an image the engine's copy cannot hold - no pixels at all (a framebuffer's colour texture, allocated for
 *     drawing into), a depth or float format, a mipmap level past the first - is the driver's: glTexImage2D on the
 *     GL texture itself (org.lwjgl.opengl.SCRaw), as Forge's call makes it, and the texture is the driver's from then
 *     on (its later rectangles go there too).
 * Its parameters, mipmaps and copies are GL's own calls on it (GLBridge.sync binds the texture each unit has: the
 * one a mod bound last, through GlStateManager, TextureManager or GL11). */
package slopcraft.forge.client;

import java.nio.Buffer;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.FloatBuffer;
import java.nio.IntBuffer;
import java.nio.ShortBuffer;

import net.minecraft.client.renderer.texture.AbstractTexture;
import net.minecraft.client.renderer.texture.TextureUtil;

public final class GLTextures {
    private GLTextures() {}

    public static int gen() { return TextureUtil.glGenTextures(); }

    public static void gen(IntBuffer out) {
        if (out == null) return;
        for (int i = out.position(); i < out.limit(); i++) out.put(i, TextureUtil.glGenTextures());
    }

    public static void delete(int id) { if (id != 0) { DRIVER.remove(id); TextureUtil.deleteTexture(id); } }

    public static void delete(IntBuffer ids) {
        if (ids == null) return;
        for (int i = ids.position(); i < ids.limit(); i++) delete(ids.get(i));
    }

    public static void bind(int id) { TextureUtil.bindTexture(id); }

    /* ---- the texture each unit has bound, by name: null for none bound since the pass began (the engine's own is
     * left as it is), "" for texture 0 */
    private static final String[] BOUND = new String[8];

    /** a texture was bound on the active unit (GlStateManager.bindTexture, TextureManager.bindTexture) */
    public static void noteBound(String name) {
        int u = Draw.activeUnitIndex();
        if (u >= 0 && u < BOUND.length) BOUND[u] = name == null ? "" : name;
    }

    /** the texture bound on a unit, as noteBound has it */
    static String boundName(int unit) { return unit >= 0 && unit < BOUND.length ? BOUND[unit] : null; }

    /** a drawing pass begins: what the engine has bound is what a mod finds */
    public static void resetBound() { java.util.Arrays.fill(BOUND, null); }

    /** a texture id as the GL texture it stands for: the engine's texture of the name the id has, or the id itself
     *  when it is no id of the layer's (a texture a mod made with GL45.glCreateTextures, or 0) */
    public static int glName(int id) {
        String n = id == 0 ? null : AbstractTexture.sc_nameOf(id);
        if (n == null) return id;
        int gl = GLBridge.textureName(n);
        return gl != 0 ? gl : id;
    }

    /** glCopyImageSubData's name: a texture, unless its target is GL_RENDERBUFFER */
    public static int glNameFor(int target, int id) { return target == 0x8D41 ? id : glName(id); }

    /* ---- the textures whose image is the driver's (a framebuffer's, a depth texture...): their ids */
    private static final java.util.Set<Integer> DRIVER = java.util.concurrent.ConcurrentHashMap.newKeySet();

    /** the texture bound on the active unit, as an id of the layer's (-1 for none) */
    private static int boundId() { return TextureUtil.sc_boundId(); }

    /** glTexImage2D(GL_TEXTURE_2D, level, internal, w, h, border, format, type, pixels) on the bound texture */
    public static void image(int target, int level, int internal, int w, int h, int border, int format, int type, Buffer pixels) {
        int id = boundId();
        int[] px = target != 3553 || level != 0 || pixels == null || !colour(internal) ? null : argb(w, h, format, type, pixels);
        if (px != null && !DRIVER.contains(id)) {
            TextureUtil.sc_image(w, h, px);
            return;
        }
        // the driver's image: allocated, or of a format the engine's copy does not keep
        if (!GLBridge.sync()) return;
        org.lwjgl.opengl.SCRaw.texImage2D(target, level, internal, w, h, border, format, type, pixels);
        if (target == 3553 && level == 0 && id >= 0) { DRIVER.add(id); TextureUtil.sc_driverImage(id, w, h); }
    }

    /** glTexSubImage2D: a rectangle of the bound texture */
    public static void subImage(int target, int level, int x, int y, int w, int h, int format, int type, Buffer pixels) {
        int id = boundId();
        if (w <= 0 || h <= 0 || pixels == null) return;
        if (target == 3553 && level == 0 && !DRIVER.contains(id)) {
            int[] px = argb(w, h, format, type, pixels);
            if (px != null) { TextureUtil.sc_subImage(x, y, w, h, px); return; }
        }
        if (!GLBridge.sync()) return;
        org.lwjgl.opengl.SCRaw.texSubImage2D(target, level, x, y, w, h, format, type, pixels);
    }

    /** an internal format the engine's RGBA copy holds as GL would (colour, 8 bits or fewer a channel) */
    private static boolean colour(int internal) {
        switch (internal) {
            case 1: case 2: case 3: case 4:                                  // the component counts of GL 1.0
            case 0x1906: case 0x1907: case 0x1908: case 0x1909: case 0x190A: // ALPHA RGB RGBA LUMINANCE LUMINANCE_ALPHA
            case 0x803C: case 0x8040: case 0x8045: case 0x804F: case 0x8050: case 0x8051: case 0x8056: case 0x8057: case 0x8058:
                return true;                // ALPHA8 LUMINANCE8 LUMINANCE8_ALPHA8 RGB4 RGB5 RGB8 RGBA4 RGB5_A1 RGBA8
            default: return false;
        }
    }

    /* ---- GL's pixel formats into ARGB */

    private static final int GL_RED = 0x1903, GL_ALPHA = 0x1906, GL_RGB = 0x1907, GL_RGBA = 0x1908, GL_LUMINANCE = 0x1909,
        GL_LUMINANCE_ALPHA = 0x190A, GL_BGR = 0x80E0, GL_BGRA = 0x80E1;
    private static final int GL_UNSIGNED_BYTE = 0x1401, GL_FLOAT = 0x1406, GL_UNSIGNED_INT_8_8_8_8 = 0x8035,
        GL_UNSIGNED_INT_8_8_8_8_REV = 0x8367;

    private static int components(int format) {
        switch (format) {
            case GL_RGBA: case GL_BGRA: return 4;
            case GL_RGB: case GL_BGR: return 3;
            case GL_LUMINANCE_ALPHA: return 2;
            case GL_RED: case GL_ALPHA: case GL_LUMINANCE: return 1;
            default: return 0;
        }
    }

    /** w*h pixels as ARGB, or null for a format or type this does not read */
    static int[] argb(int w, int h, int format, int type, Buffer pixels) {
        int n = components(format);
        if (n == 0 || w <= 0 || h <= 0) return null;
        int count = w * h;
        float[] f = null;
        byte[] b = null;
        if (type == GL_FLOAT) {
            if (!(pixels instanceof FloatBuffer)) return null;
            FloatBuffer fb = (FloatBuffer) pixels;
            f = new float[Math.min(fb.remaining(), count * n)];
            for (int i = 0; i < f.length; i++) f[i] = fb.get(fb.position() + i);
        } else if (type == GL_UNSIGNED_BYTE || type == GL_UNSIGNED_INT_8_8_8_8 || type == GL_UNSIGNED_INT_8_8_8_8_REV) {
            b = bytes(pixels);
            if (b == null) return null;
        } else return null;
        int[] out = new int[count];
        int[] c = new int[4];
        for (int p = 0; p < count; p++) {
            if (b != null) {
                int o = p * n;
                if (o + n > b.length) break;
                if (n == 4 && type == GL_UNSIGNED_INT_8_8_8_8) {
                    // a 32-bit value per pixel, the first component in its high byte: in memory (little endian) reversed
                    for (int k = 0; k < 4; k++) c[k] = b[o + 3 - k] & 255;
                } else for (int k = 0; k < n; k++) c[k] = b[o + k] & 255;   // bytes and _REV: the components in order
            } else {
                int o = p * n;
                if (o + n > f.length) break;
                for (int k = 0; k < n; k++) c[k] = Math.max(0, Math.min(255, Math.round(f[o + k] * 255.0F)));
            }
            int r, g, bl, a;
            switch (format) {
                case GL_RGBA: r = c[0]; g = c[1]; bl = c[2]; a = c[3]; break;
                case GL_BGRA: bl = c[0]; g = c[1]; r = c[2]; a = c[3]; break;
                case GL_RGB: r = c[0]; g = c[1]; bl = c[2]; a = 255; break;
                case GL_BGR: bl = c[0]; g = c[1]; r = c[2]; a = 255; break;
                case GL_LUMINANCE_ALPHA: r = g = bl = c[0]; a = c[1]; break;
                case GL_ALPHA: r = g = bl = 255; a = c[0]; break;
                case GL_RED: r = c[0]; g = bl = 0; a = 255; break;
                default: r = g = bl = c[0]; a = 255; break;           // luminance
            }
            out[p] = a << 24 | r << 16 | g << 8 | bl;
        }
        return out;
    }

    /** the buffer's remaining contents as the bytes GL would read from memory (a direct buffer of ints is in the
     *  machine's order, little endian) */
    private static byte[] bytes(Buffer pixels) {
        if (pixels instanceof ByteBuffer) {
            ByteBuffer bb = ((ByteBuffer) pixels).duplicate();
            byte[] b = new byte[bb.remaining()];
            bb.get(b);
            return b;
        }
        if (pixels instanceof IntBuffer) {
            IntBuffer ib = (IntBuffer) pixels;
            boolean le = ib.order() == ByteOrder.LITTLE_ENDIAN;
            int n = ib.remaining();
            byte[] b = new byte[n * 4];
            for (int i = 0; i < n; i++) {
                int v = ib.get(ib.position() + i);
                for (int k = 0; k < 4; k++) b[i * 4 + k] = (byte) (le ? v >>> (8 * k) : v >>> (24 - 8 * k));
            }
            return b;
        }
        if (pixels instanceof ShortBuffer) {
            ShortBuffer sb = (ShortBuffer) pixels;
            boolean le = sb.order() == ByteOrder.LITTLE_ENDIAN;
            int n = sb.remaining();
            byte[] b = new byte[n * 2];
            for (int i = 0; i < n; i++) {
                int v = sb.get(sb.position() + i);
                b[i * 2] = (byte) (le ? v : v >>> 8);
                b[i * 2 + 1] = (byte) (le ? v >>> 8 : v);
            }
            return b;
        }
        return null;
    }
}

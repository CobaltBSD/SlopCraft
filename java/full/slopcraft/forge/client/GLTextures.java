/* GLTextures - a mod's own GL texture objects (GL11.glGenTextures, glBindTexture, glTexImage2D, glTexSubImage2D,
 * glDeleteTextures, glGetTexLevelParameteri; java/tools/gen_gl11.py puts the calls here).
 *
 * A texture id in this layer names an engine texture of the mod's own pixels (AbstractTexture.sc_newId,
 * TextureUtil): the replay of a mod's drawing binds textures by name, and the engine draws them. So a texture made
 * through GL is one of those - made by TextureUtil.glGenTextures, its pixels kept by TextureUtil at the size the
 * mod gave and handed to the engine as they change - and the pixels a mod passes in GL's formats (RGBA or BGRA bytes,
 * packed ints, RGB, luminance, alpha) are turned into the ARGB TextureUtil keeps. Only level 0 is kept: the engine
 * draws without mipmaps. A minimap's tiles (JourneyMap, Xaero's) are textures of this kind. */
package slopcraft.forge.client;

import java.nio.Buffer;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.FloatBuffer;
import java.nio.IntBuffer;
import java.nio.ShortBuffer;

import net.minecraft.client.renderer.texture.TextureUtil;

public final class GLTextures {
    private GLTextures() {}

    public static int gen() { return TextureUtil.glGenTextures(); }

    public static void gen(IntBuffer out) {
        if (out == null) return;
        for (int i = out.position(); i < out.limit(); i++) out.put(i, TextureUtil.glGenTextures());
    }

    public static void delete(int id) { if (id != 0) TextureUtil.deleteTexture(id); }

    public static void delete(IntBuffer ids) {
        if (ids == null) return;
        for (int i = ids.position(); i < ids.limit(); i++) delete(ids.get(i));
    }

    public static void bind(int id) { TextureUtil.bindTexture(id); }

    /** glTexImage2D(GL_TEXTURE_2D, level, internal, w, h, border, format, type, pixels): the bound texture made w x h,
     *  with the pixels when there are any */
    public static void image(int level, int w, int h, int format, int type, Buffer pixels) {
        if (level != 0 || w <= 0 || h <= 0) return;
        TextureUtil.sc_image(w, h, pixels == null ? null : argb(w, h, format, type, pixels));
    }

    /** glTexSubImage2D: a rectangle of the bound texture */
    public static void subImage(int level, int x, int y, int w, int h, int format, int type, Buffer pixels) {
        if (level != 0 || w <= 0 || h <= 0 || pixels == null) return;
        int[] px = argb(w, h, format, type, pixels);
        if (px != null) TextureUtil.sc_subImage(x, y, w, h, px);
    }

    /** glGetTexLevelParameteri of the bound texture: its width, height, internal format (RGBA8) */
    public static int levelParameter(int level, int pname) {
        if (level != 0) return 0;
        switch (pname) {
            case 0x1000: return TextureUtil.sc_size(0);
            case 0x1001: return TextureUtil.sc_size(1);
            case 0x1003: return 0x8058;
            default: return 0;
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
        if (n == 0) return null;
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

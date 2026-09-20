/* Minecraft 1.12.2 API, written from scratch for SlopCraft. sin/cos use vanilla's 65536-entry table so mods get the
 * same values as on vanilla. */
package net.minecraft.util.math;

import java.util.Random;
import java.util.UUID;

public class MathHelper {
    public static final float SQRT_2 = sqrt(2.0F);
    private static final float[] SIN_TABLE = new float[65536];
    static { for (int i = 0; i < 65536; ++i) SIN_TABLE[i] = (float) Math.sin(i * Math.PI * 2.0D / 65536.0D); }
    public static float sin(float f) { return SIN_TABLE[(int) (f * 10430.378F) & 65535]; }
    public static float cos(float f) { return SIN_TABLE[(int) (f * 10430.378F + 16384.0F) & 65535]; }
    public static float sqrt(float f) { return (float) Math.sqrt(f); }
    public static float sqrt(double d) { return (float) Math.sqrt(d); }
    public static int floor(float f) { int i = (int) f; return f < i ? i - 1 : i; }
    public static int fastFloor(double d) { return (int) (d + 1024.0D) - 1024; }
    public static int floor(double d) { int i = (int) d; return d < i ? i - 1 : i; }
    public static long lfloor(double d) { long l = (long) d; return d < l ? l - 1L : l; }
    public static int absFloor(double d) { return (int) (d >= 0.0D ? d : -d + 1.0D); }
    public static float abs(float f) { return f >= 0.0F ? f : -f; }
    public static int abs(int i) { return i >= 0 ? i : -i; }
    public static int ceil(float f) { int i = (int) f; return f > i ? i + 1 : i; }
    public static int ceil(double d) { int i = (int) d; return d > i ? i + 1 : i; }
    public static int clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
    public static float clamp(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
    public static double clamp(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }
    public static double clampedLerp(double lo, double hi, double t) { return t < 0.0D ? lo : t > 1.0D ? hi : lo + (hi - lo) * t; }
    public static double absMax(double a, double b) { if (a < 0.0D) a = -a; if (b < 0.0D) b = -b; return a > b ? a : b; }
    public static int intFloorDiv(int a, int b) { return a < 0 ? -((-a - 1) / b) - 1 : a / b; }
    public static int getInt(Random r, int lo, int hi) { return lo >= hi ? lo : r.nextInt(hi - lo + 1) + lo; }
    public static float nextFloat(Random r, float lo, float hi) { return lo >= hi ? lo : r.nextFloat() * (hi - lo) + lo; }
    public static double nextDouble(Random r, double lo, double hi) { return lo >= hi ? lo : r.nextDouble() * (hi - lo) + lo; }
    public static double average(long[] a) { long s = 0; for (long l : a) s += l; return (double) s / a.length; }
    public static boolean epsilonEquals(float a, float b) { return abs(b - a) < 1.0E-5F; }
    public static int normalizeAngle(int a, int b) { return Math.floorMod(a, b); }
    public static float positiveModulo(float a, float b) { return (a % b + b) % b; }
    public static double positiveModulo(double a, double b) { return (a % b + b) % b; }
    public static float wrapDegrees(float v) { v = v % 360.0F; if (v >= 180.0F) v -= 360.0F; if (v < -180.0F) v += 360.0F; return v; }
    public static double wrapDegrees(double v) { v = v % 360.0D; if (v >= 180.0D) v -= 360.0D; if (v < -180.0D) v += 360.0D; return v; }
    public static int wrapDegrees(int v) { v = v % 360; if (v >= 180) v -= 360; if (v < -180) v += 360; return v; }
    public static int getInt(String s, int def) { try { return Integer.parseInt(s); } catch (Throwable t) { return def; } }
    public static int getInt(String s, int def, int min) { return Math.max(min, getInt(s, def)); }
    public static double getDouble(String s, double def) { try { return Double.parseDouble(s); } catch (Throwable t) { return def; } }
    public static double getDouble(String s, double def, double min) { return Math.max(min, getDouble(s, def)); }
    public static int smallestEncompassingPowerOfTwo(int v) { int i = v - 1; i |= i >> 1; i |= i >> 2; i |= i >> 4; i |= i >> 8; i |= i >> 16; return i + 1; }
    private static boolean isPowerOfTwo(int v) { return v != 0 && (v & v - 1) == 0; }
    public static int log2DeBruijn(int v) { v = isPowerOfTwo(v) ? v : smallestEncompassingPowerOfTwo(v); return 31 - Integer.numberOfLeadingZeros(v); }
    public static int log2(int v) { return log2DeBruijn(v) - (isPowerOfTwo(v) ? 0 : 1); }
    public static int roundUp(int n, int m) { if (m == 0) return 0; if (n == 0) return m; if (n < 0) m *= -1; int r = n % m; return r == 0 ? n : n + m - r; }
    public static int rgb(float r, float g, float b) { return rgb(floor(r * 255.0F), floor(g * 255.0F), floor(b * 255.0F)); }
    public static int rgb(int r, int g, int b) { return (r << 8 | g) << 8 | b; }
    public static int multiplyColor(int a, int b) {
        int r = (a & 0xFF0000) >> 16, g = (a & 0xFF00) >> 8, bl = a & 0xFF;
        int r2 = (b & 0xFF0000) >> 16, g2 = (b & 0xFF00) >> 8, b2 = b & 0xFF;
        return (a & 0xFF000000) | (int) ((float) r * r2 / 255.0F) << 16 | (int) ((float) g * g2 / 255.0F) << 8 | (int) ((float) bl * b2 / 255.0F);
    }
    public static double frac(double d) { return d - Math.floor(d); }
    public static long getPositionRandom(Vec3i p) { return getCoordinateRandom(p.getX(), p.getY(), p.getZ()); }
    public static long getCoordinateRandom(int x, int y, int z) { long l = (long) (x * 3129871) ^ (long) z * 116129781L ^ (long) y; l = l * l * 42317861L + l * 11L; return l; }
    public static UUID getRandomUUID(Random r) { long a = r.nextLong() & -61441L | 16384L, b = r.nextLong() & 4611686018427387903L | Long.MIN_VALUE; return new UUID(a, b); }
    public static UUID getRandomUUID() { return getRandomUUID(new Random()); }
    public static double pct(double v, double lo, double hi) { return (v - lo) / (hi - lo); }
    public static double atan2(double y, double x) { return Math.atan2(y, x); }
    public static double fastInvSqrt(double d) { return 1.0D / Math.sqrt(d); }
    public static int hsvToRGB(float hue, float sat, float val) {
        int i = (int) (hue * 6.0F) % 6;
        float f = hue * 6.0F - (float) i, p = val * (1.0F - sat), q = val * (1.0F - f * sat), t = val * (1.0F - (1.0F - f) * sat);
        float r, g, b;
        switch (i) {
            case 0: r = val; g = t; b = p; break;
            case 1: r = q; g = val; b = p; break;
            case 2: r = p; g = val; b = t; break;
            case 3: r = p; g = q; b = val; break;
            case 4: r = t; g = p; b = val; break;
            default: r = val; g = p; b = q; break;
        }
        return clamp((int) (r * 255.0F), 0, 255) << 16 | clamp((int) (g * 255.0F), 0, 255) << 8 | clamp((int) (b * 255.0F), 0, 255);
    }
    public static int hash(int v) { v = v ^ v >>> 16; v = v * -2048144789; v = v ^ v >>> 13; v = v * -1028477387; return v ^ v >>> 16; }
}

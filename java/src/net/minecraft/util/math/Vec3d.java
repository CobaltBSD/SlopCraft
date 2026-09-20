/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.util.math;

public class Vec3d {
    public static final Vec3d ZERO = new Vec3d(0.0D, 0.0D, 0.0D);
    public final double x, y, z;
    public Vec3d(double x, double y, double z) {
        if (x == -0.0D) x = 0.0D;
        if (y == -0.0D) y = 0.0D;
        if (z == -0.0D) z = 0.0D;
        this.x = x; this.y = y; this.z = z;
    }
    public Vec3d(Vec3i v) { this(v.getX(), v.getY(), v.getZ()); }
    public Vec3d subtractReverse(Vec3d v) { return new Vec3d(v.x - x, v.y - y, v.z - z); }
    public Vec3d normalize() { double d = Math.sqrt(x * x + y * y + z * z); return d < 1.0E-4D ? ZERO : new Vec3d(x / d, y / d, z / d); }
    public double dotProduct(Vec3d v) { return x * v.x + y * v.y + z * v.z; }
    public Vec3d crossProduct(Vec3d v) { return new Vec3d(y * v.z - z * v.y, z * v.x - x * v.z, x * v.y - y * v.x); }
    public Vec3d subtract(Vec3d v) { return subtract(v.x, v.y, v.z); }
    public Vec3d subtract(double a, double b, double c) { return add(-a, -b, -c); }
    public Vec3d add(Vec3d v) { return add(v.x, v.y, v.z); }
    public Vec3d add(double a, double b, double c) { return new Vec3d(x + a, y + b, z + c); }
    public double distanceTo(Vec3d v) { return Math.sqrt(squareDistanceTo(v)); }
    public double squareDistanceTo(Vec3d v) { return squareDistanceTo(v.x, v.y, v.z); }
    public double squareDistanceTo(double a, double b, double c) { double dx = a - x, dy = b - y, dz = c - z; return dx * dx + dy * dy + dz * dz; }
    public Vec3d scale(double f) { return new Vec3d(x * f, y * f, z * f); }
    public double length() { return Math.sqrt(x * x + y * y + z * z); }
    public double lengthSquared() { return x * x + y * y + z * z; }
    public Vec3d getIntermediateWithXValue(Vec3d v, double val) {
        double dx = v.x - x, dy = v.y - y, dz = v.z - z;
        if (dx * dx < 1.0000000116860974E-7D) return null;
        double t = (val - x) / dx;
        return t >= 0.0D && t <= 1.0D ? new Vec3d(x + dx * t, y + dy * t, z + dz * t) : null;
    }
    public Vec3d getIntermediateWithYValue(Vec3d v, double val) {
        double dx = v.x - x, dy = v.y - y, dz = v.z - z;
        if (dy * dy < 1.0000000116860974E-7D) return null;
        double t = (val - y) / dy;
        return t >= 0.0D && t <= 1.0D ? new Vec3d(x + dx * t, y + dy * t, z + dz * t) : null;
    }
    public Vec3d getIntermediateWithZValue(Vec3d v, double val) {
        double dx = v.x - x, dy = v.y - y, dz = v.z - z;
        if (dz * dz < 1.0000000116860974E-7D) return null;
        double t = (val - z) / dz;
        return t >= 0.0D && t <= 1.0D ? new Vec3d(x + dx * t, y + dy * t, z + dz * t) : null;
    }
    public boolean equals(Object o) {
        if (this == o) return true;
        if (!(o instanceof Vec3d)) return false;
        Vec3d v = (Vec3d) o;
        return Double.compare(v.x, x) == 0 && Double.compare(v.y, y) == 0 && Double.compare(v.z, z) == 0;
    }
    public int hashCode() {
        long l = Double.doubleToLongBits(x);
        int h = (int) (l ^ l >>> 32);
        l = Double.doubleToLongBits(y);
        h = 31 * h + (int) (l ^ l >>> 32);
        l = Double.doubleToLongBits(z);
        return 31 * h + (int) (l ^ l >>> 32);
    }
    public String toString() { return "(" + x + ", " + y + ", " + z + ")"; }
    public Vec3d rotatePitch(float a) { float c = MathHelper.cos(a), s = MathHelper.sin(a); return new Vec3d(x, y * c + z * s, z * c - y * s); }
    public Vec3d rotateYaw(float a) { float c = MathHelper.cos(a), s = MathHelper.sin(a); return new Vec3d(x * c + z * s, y, z * c - x * s); }
    public static Vec3d fromPitchYaw(float pitch, float yaw) {
        float f = MathHelper.cos(-yaw * 0.017453292F - (float) Math.PI), f1 = MathHelper.sin(-yaw * 0.017453292F - (float) Math.PI);
        float f2 = -MathHelper.cos(-pitch * 0.017453292F), f3 = MathHelper.sin(-pitch * 0.017453292F);
        return new Vec3d(f1 * f2, f3, f * f2);
    }
}

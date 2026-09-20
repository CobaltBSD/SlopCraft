/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.util.math;

public class Vec3i implements Comparable<Vec3i> {
    public static final Vec3i NULL_VECTOR = new Vec3i(0, 0, 0);
    private final int x, y, z;
    public Vec3i(int x, int y, int z) { this.x = x; this.y = y; this.z = z; }
    public Vec3i(double x, double y, double z) { this(MathHelper.floor(x), MathHelper.floor(y), MathHelper.floor(z)); }
    public boolean equals(Object o) {
        if (this == o) return true;
        if (!(o instanceof Vec3i)) return false;
        Vec3i v = (Vec3i) o;
        return x == v.getX() && y == v.getY() && z == v.getZ();
    }
    public int hashCode() { return (getY() + getZ() * 31) * 31 + getX(); }
    public int compareTo(Vec3i o) {
        if (getY() == o.getY()) return getZ() == o.getZ() ? getX() - o.getX() : getZ() - o.getZ();
        return getY() - o.getY();
    }
    public int getX() { return x; }
    public int getY() { return y; }
    public int getZ() { return z; }
    public Vec3i crossProduct(Vec3i v) { return new Vec3i(getY() * v.getZ() - getZ() * v.getY(), getZ() * v.getX() - getX() * v.getZ(), getX() * v.getY() - getY() * v.getX()); }
    public double getDistance(int px, int py, int pz) { double dx = getX() - px, dy = getY() - py, dz = getZ() - pz; return Math.sqrt(dx * dx + dy * dy + dz * dz); }
    public double distanceSq(double px, double py, double pz) { double dx = getX() - px, dy = getY() - py, dz = getZ() - pz; return dx * dx + dy * dy + dz * dz; }
    public double distanceSqToCenter(double px, double py, double pz) { double dx = getX() + 0.5D - px, dy = getY() + 0.5D - py, dz = getZ() + 0.5D - pz; return dx * dx + dy * dy + dz * dz; }
    public double distanceSq(Vec3i v) { return distanceSq(v.getX(), v.getY(), v.getZ()); }
    public String toString() { return com.google.common.base.MoreObjects.toStringHelper(this).add("x", getX()).add("y", getY()).add("z", getZ()).toString(); }
}

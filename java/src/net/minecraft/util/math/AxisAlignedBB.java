/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.util.math;

import net.minecraft.util.EnumFacing;

public class AxisAlignedBB {
    public final double minX, minY, minZ, maxX, maxY, maxZ;
    public AxisAlignedBB(double x1, double y1, double z1, double x2, double y2, double z2) {
        minX = Math.min(x1, x2); minY = Math.min(y1, y2); minZ = Math.min(z1, z2);
        maxX = Math.max(x1, x2); maxY = Math.max(y1, y2); maxZ = Math.max(z1, z2);
    }
    public AxisAlignedBB(BlockPos p) { this(p.getX(), p.getY(), p.getZ(), p.getX() + 1, p.getY() + 1, p.getZ() + 1); }
    public AxisAlignedBB(BlockPos a, BlockPos b) { this(a.getX(), a.getY(), a.getZ(), b.getX(), b.getY(), b.getZ()); }
    public AxisAlignedBB(Vec3d a, Vec3d b) { this(a.x, a.y, a.z, b.x, b.y, b.z); }
    public AxisAlignedBB setMaxY(double y) { return new AxisAlignedBB(minX, minY, minZ, maxX, y, maxZ); }
    public boolean equals(Object o) {
        if (this == o) return true;
        if (!(o instanceof AxisAlignedBB)) return false;
        AxisAlignedBB b = (AxisAlignedBB) o;
        return Double.compare(b.minX, minX) == 0 && Double.compare(b.minY, minY) == 0 && Double.compare(b.minZ, minZ) == 0
            && Double.compare(b.maxX, maxX) == 0 && Double.compare(b.maxY, maxY) == 0 && Double.compare(b.maxZ, maxZ) == 0;
    }
    public int hashCode() { return java.util.Arrays.hashCode(new double[]{minX, minY, minZ, maxX, maxY, maxZ}); }
    public AxisAlignedBB contract(double x, double y, double z) {
        double a = minX, b = minY, c = minZ, d = maxX, e = maxY, f = maxZ;
        if (x < 0.0D) a -= x; else if (x > 0.0D) d -= x;
        if (y < 0.0D) b -= y; else if (y > 0.0D) e -= y;
        if (z < 0.0D) c -= z; else if (z > 0.0D) f -= z;
        return new AxisAlignedBB(a, b, c, d, e, f);
    }
    public AxisAlignedBB expand(double x, double y, double z) {
        double a = minX, b = minY, c = minZ, d = maxX, e = maxY, f = maxZ;
        if (x < 0.0D) a += x; else if (x > 0.0D) d += x;
        if (y < 0.0D) b += y; else if (y > 0.0D) e += y;
        if (z < 0.0D) c += z; else if (z > 0.0D) f += z;
        return new AxisAlignedBB(a, b, c, d, e, f);
    }
    public AxisAlignedBB grow(double x, double y, double z) { return new AxisAlignedBB(minX - x, minY - y, minZ - z, maxX + x, maxY + y, maxZ + z); }
    public AxisAlignedBB grow(double v) { return grow(v, v, v); }
    public AxisAlignedBB intersect(AxisAlignedBB o) { return new AxisAlignedBB(Math.max(minX, o.minX), Math.max(minY, o.minY), Math.max(minZ, o.minZ), Math.min(maxX, o.maxX), Math.min(maxY, o.maxY), Math.min(maxZ, o.maxZ)); }
    public AxisAlignedBB union(AxisAlignedBB o) { return new AxisAlignedBB(Math.min(minX, o.minX), Math.min(minY, o.minY), Math.min(minZ, o.minZ), Math.max(maxX, o.maxX), Math.max(maxY, o.maxY), Math.max(maxZ, o.maxZ)); }
    public AxisAlignedBB offset(double x, double y, double z) { return new AxisAlignedBB(minX + x, minY + y, minZ + z, maxX + x, maxY + y, maxZ + z); }
    public AxisAlignedBB offset(BlockPos p) { return offset(p.getX(), p.getY(), p.getZ()); }
    public AxisAlignedBB offset(Vec3d v) { return offset(v.x, v.y, v.z); }
    public double calculateXOffset(AxisAlignedBB o, double off) {
        if (o.maxY > minY && o.minY < maxY && o.maxZ > minZ && o.minZ < maxZ) {
            if (off > 0.0D && o.maxX <= minX) { double d = minX - o.maxX; if (d < off) off = d; }
            else if (off < 0.0D && o.minX >= maxX) { double d = maxX - o.minX; if (d > off) off = d; }
        }
        return off;
    }
    public double calculateYOffset(AxisAlignedBB o, double off) {
        if (o.maxX > minX && o.minX < maxX && o.maxZ > minZ && o.minZ < maxZ) {
            if (off > 0.0D && o.maxY <= minY) { double d = minY - o.maxY; if (d < off) off = d; }
            else if (off < 0.0D && o.minY >= maxY) { double d = maxY - o.minY; if (d > off) off = d; }
        }
        return off;
    }
    public double calculateZOffset(AxisAlignedBB o, double off) {
        if (o.maxX > minX && o.minX < maxX && o.maxY > minY && o.minY < maxY) {
            if (off > 0.0D && o.maxZ <= minZ) { double d = minZ - o.maxZ; if (d < off) off = d; }
            else if (off < 0.0D && o.minZ >= maxZ) { double d = maxZ - o.minZ; if (d > off) off = d; }
        }
        return off;
    }
    public boolean intersects(AxisAlignedBB o) { return intersects(o.minX, o.minY, o.minZ, o.maxX, o.maxY, o.maxZ); }
    public boolean intersects(double x1, double y1, double z1, double x2, double y2, double z2) { return minX < x2 && maxX > x1 && minY < y2 && maxY > y1 && minZ < z2 && maxZ > z1; }
    public boolean intersects(Vec3d a, Vec3d b) { return intersects(Math.min(a.x, b.x), Math.min(a.y, b.y), Math.min(a.z, b.z), Math.max(a.x, b.x), Math.max(a.y, b.y), Math.max(a.z, b.z)); }
    public boolean contains(Vec3d v) { return v.x > minX && v.x < maxX && v.y > minY && v.y < maxY && v.z > minZ && v.z < maxZ; }
    public double getAverageEdgeLength() { return (maxX - minX + maxY - minY + maxZ - minZ) / 3.0D; }
    public AxisAlignedBB shrink(double v) { return grow(-v); }
    public RayTraceResult calculateIntercept(Vec3d a, Vec3d b) {
        Vec3d best = null;
        EnumFacing face = null;
        Vec3d[] cand = {
            valid(a.getIntermediateWithXValue(b, minX), 0), valid(a.getIntermediateWithXValue(b, maxX), 0),
            valid(a.getIntermediateWithYValue(b, minY), 1), valid(a.getIntermediateWithYValue(b, maxY), 1),
            valid(a.getIntermediateWithZValue(b, minZ), 2), valid(a.getIntermediateWithZValue(b, maxZ), 2)};
        EnumFacing[] faces = {EnumFacing.WEST, EnumFacing.EAST, EnumFacing.DOWN, EnumFacing.UP, EnumFacing.NORTH, EnumFacing.SOUTH};
        for (int i = 0; i < 6; i++) {
            if (cand[i] == null) continue;
            if (best == null || a.squareDistanceTo(cand[i]) < a.squareDistanceTo(best)) { best = cand[i]; face = faces[i]; }
        }
        return best == null ? null : new RayTraceResult(best, face);
    }
    private Vec3d valid(Vec3d v, int axis) {
        if (v == null) return null;
        switch (axis) {
            case 0: return intersectsWithYZ(v) ? v : null;
            case 1: return intersectsWithXZ(v) ? v : null;
            default: return intersectsWithXY(v) ? v : null;
        }
    }
    public boolean intersectsWithYZ(Vec3d v) { return v.y >= minY && v.y <= maxY && v.z >= minZ && v.z <= maxZ; }
    public boolean intersectsWithXZ(Vec3d v) { return v.x >= minX && v.x <= maxX && v.z >= minZ && v.z <= maxZ; }
    public boolean intersectsWithXY(Vec3d v) { return v.x >= minX && v.x <= maxX && v.y >= minY && v.y <= maxY; }
    public String toString() { return "box[" + minX + ", " + minY + ", " + minZ + " -> " + maxX + ", " + maxY + ", " + maxZ + "]"; }
    public boolean hasNaN() { return Double.isNaN(minX) || Double.isNaN(minY) || Double.isNaN(minZ) || Double.isNaN(maxX) || Double.isNaN(maxY) || Double.isNaN(maxZ); }
    public Vec3d getCenter() { return new Vec3d(minX + (maxX - minX) * 0.5D, minY + (maxY - minY) * 0.5D, minZ + (maxZ - minZ) * 0.5D); }
}

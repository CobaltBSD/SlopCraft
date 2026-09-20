/* Minecraft 1.12.2 API, written from scratch for SlopCraft (the long packing matches vanilla: 26/12/26 bits). */
package net.minecraft.util.math;

import java.util.*;
import net.minecraft.entity.Entity;
import net.minecraft.util.EnumFacing;
import net.minecraft.util.Rotation;

public class BlockPos extends Vec3i {
    public static final BlockPos ORIGIN = new BlockPos(0, 0, 0);
    private static final int NUM_X_BITS = 26, NUM_Z_BITS = NUM_X_BITS, NUM_Y_BITS = 64 - NUM_X_BITS - NUM_Z_BITS;
    private static final int Y_SHIFT = NUM_Z_BITS, X_SHIFT = Y_SHIFT + NUM_Y_BITS;
    private static final long X_MASK = (1L << NUM_X_BITS) - 1L, Y_MASK = (1L << NUM_Y_BITS) - 1L, Z_MASK = (1L << NUM_Z_BITS) - 1L;

    public BlockPos(int x, int y, int z) { super(x, y, z); }
    public BlockPos(double x, double y, double z) { super(x, y, z); }
    public BlockPos(Entity e) { this(e.posX, e.posY, e.posZ); }
    public BlockPos(Vec3d v) { this(v.x, v.y, v.z); }
    public BlockPos(Vec3i v) { this(v.getX(), v.getY(), v.getZ()); }

    public BlockPos add(double x, double y, double z) { return x == 0.0D && y == 0.0D && z == 0.0D ? this : new BlockPos(getX() + x, getY() + y, getZ() + z); }
    public BlockPos add(int x, int y, int z) { return x == 0 && y == 0 && z == 0 ? this : new BlockPos(getX() + x, getY() + y, getZ() + z); }
    public BlockPos add(Vec3i v) { return add(v.getX(), v.getY(), v.getZ()); }
    public BlockPos subtract(Vec3i v) { return add(-v.getX(), -v.getY(), -v.getZ()); }
    public BlockPos up() { return up(1); }
    public BlockPos up(int n) { return offset(EnumFacing.UP, n); }
    public BlockPos down() { return down(1); }
    public BlockPos down(int n) { return offset(EnumFacing.DOWN, n); }
    public BlockPos north() { return north(1); }
    public BlockPos north(int n) { return offset(EnumFacing.NORTH, n); }
    public BlockPos south() { return south(1); }
    public BlockPos south(int n) { return offset(EnumFacing.SOUTH, n); }
    public BlockPos west() { return west(1); }
    public BlockPos west(int n) { return offset(EnumFacing.WEST, n); }
    public BlockPos east() { return east(1); }
    public BlockPos east(int n) { return offset(EnumFacing.EAST, n); }
    public BlockPos offset(EnumFacing f) { return offset(f, 1); }
    public BlockPos offset(EnumFacing f, int n) { return n == 0 ? this : new BlockPos(getX() + f.getXOffset() * n, getY() + f.getYOffset() * n, getZ() + f.getZOffset() * n); }
    public BlockPos rotate(Rotation r) {
        switch (r) {
            case CLOCKWISE_90: return new BlockPos(-getZ(), getY(), getX());
            case CLOCKWISE_180: return new BlockPos(-getX(), getY(), -getZ());
            case COUNTERCLOCKWISE_90: return new BlockPos(getZ(), getY(), -getX());
            default: return this;
        }
    }
    public BlockPos crossProduct(Vec3i v) { return new BlockPos(getY() * v.getZ() - getZ() * v.getY(), getZ() * v.getX() - getX() * v.getZ(), getX() * v.getY() - getY() * v.getX()); }
    public long toLong() { return ((long) getX() & X_MASK) << X_SHIFT | ((long) getY() & Y_MASK) << Y_SHIFT | ((long) getZ() & Z_MASK); }
    public static BlockPos fromLong(long l) {
        int x = (int) (l << 64 - X_SHIFT - NUM_X_BITS >> 64 - NUM_X_BITS);
        int y = (int) (l << 64 - Y_SHIFT - NUM_Y_BITS >> 64 - NUM_Y_BITS);
        int z = (int) (l << 64 - NUM_Z_BITS >> 64 - NUM_Z_BITS);
        return new BlockPos(x, y, z);
    }
    public static Iterable<BlockPos> getAllInBox(BlockPos a, BlockPos b) {
        return getAllInBox(Math.min(a.getX(), b.getX()), Math.min(a.getY(), b.getY()), Math.min(a.getZ(), b.getZ()), Math.max(a.getX(), b.getX()), Math.max(a.getY(), b.getY()), Math.max(a.getZ(), b.getZ()));
    }
    public static Iterable<BlockPos> getAllInBox(int x0, int y0, int z0, int x1, int y1, int z1) {
        List<BlockPos> l = new ArrayList<>();
        for (int y = y0; y <= y1; y++) for (int z = z0; z <= z1; z++) for (int x = x0; x <= x1; x++) l.add(new BlockPos(x, y, z));
        /* vanilla iterates x fastest, then y, then z */
        l.sort((p, q) -> p.getZ() != q.getZ() ? Integer.compare(p.getZ(), q.getZ()) : p.getY() != q.getY() ? Integer.compare(p.getY(), q.getY()) : Integer.compare(p.getX(), q.getX()));
        return l;
    }
    public BlockPos toImmutable() { return this; }
    public static Iterable<MutableBlockPos> getAllInBoxMutable(BlockPos a, BlockPos b) {
        return getAllInBoxMutable(Math.min(a.getX(), b.getX()), Math.min(a.getY(), b.getY()), Math.min(a.getZ(), b.getZ()), Math.max(a.getX(), b.getX()), Math.max(a.getY(), b.getY()), Math.max(a.getZ(), b.getZ()));
    }
    public static Iterable<MutableBlockPos> getAllInBoxMutable(int x0, int y0, int z0, int x1, int y1, int z1) {
        List<MutableBlockPos> l = new ArrayList<>();
        for (int z = z0; z <= z1; z++) for (int y = y0; y <= y1; y++) for (int x = x0; x <= x1; x++) l.add(new MutableBlockPos(x, y, z));
        return l;
    }

    public static class MutableBlockPos extends BlockPos {
        protected int x, y, z;
        public MutableBlockPos() { this(0, 0, 0); }
        public MutableBlockPos(BlockPos p) { this(p.getX(), p.getY(), p.getZ()); }
        public MutableBlockPos(int x, int y, int z) { super(0, 0, 0); this.x = x; this.y = y; this.z = z; }
        public BlockPos add(double dx, double dy, double dz) { return super.add(dx, dy, dz).toImmutable(); }
        public BlockPos add(int dx, int dy, int dz) { return super.add(dx, dy, dz).toImmutable(); }
        public BlockPos offset(EnumFacing f, int n) { return super.offset(f, n).toImmutable(); }
        public BlockPos rotate(Rotation r) { return super.rotate(r).toImmutable(); }
        public int getX() { return x; }
        public int getY() { return y; }
        public int getZ() { return z; }
        public MutableBlockPos setPos(int x, int y, int z) { this.x = x; this.y = y; this.z = z; return this; }
        public MutableBlockPos setPos(Entity e) { return setPos(e.posX, e.posY, e.posZ); }
        public MutableBlockPos setPos(double x, double y, double z) { return setPos(MathHelper.floor(x), MathHelper.floor(y), MathHelper.floor(z)); }
        public MutableBlockPos setPos(Vec3i v) { return setPos(v.getX(), v.getY(), v.getZ()); }
        public MutableBlockPos move(EnumFacing f) { return move(f, 1); }
        public MutableBlockPos move(EnumFacing f, int n) { return setPos(x + f.getXOffset() * n, y + f.getYOffset() * n, z + f.getZOffset() * n); }
        public void setY(int y) { this.y = y; }
        public BlockPos toImmutable() { return new BlockPos(this); }
    }

    public static final class PooledMutableBlockPos extends MutableBlockPos {
        private PooledMutableBlockPos(int x, int y, int z) { super(x, y, z); }
        public static PooledMutableBlockPos retain() { return retain(0, 0, 0); }
        public static PooledMutableBlockPos retain(double x, double y, double z) { return retain(MathHelper.floor(x), MathHelper.floor(y), MathHelper.floor(z)); }
        public static PooledMutableBlockPos retain(Vec3i v) { return retain(v.getX(), v.getY(), v.getZ()); }
        public static PooledMutableBlockPos retain(int x, int y, int z) { return new PooledMutableBlockPos(x, y, z); }
        public void release() {}
        public PooledMutableBlockPos setPos(int x, int y, int z) { return (PooledMutableBlockPos) super.setPos(x, y, z); }
        public PooledMutableBlockPos setPos(Entity e) { return (PooledMutableBlockPos) super.setPos(e); }
        public PooledMutableBlockPos setPos(double x, double y, double z) { return (PooledMutableBlockPos) super.setPos(x, y, z); }
        public PooledMutableBlockPos setPos(Vec3i v) { return (PooledMutableBlockPos) super.setPos(v); }
        public PooledMutableBlockPos move(EnumFacing f) { return (PooledMutableBlockPos) super.move(f); }
        public PooledMutableBlockPos move(EnumFacing f, int n) { return (PooledMutableBlockPos) super.move(f, n); }
    }
}

/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.util.math;

import net.minecraft.entity.Entity;

public class ChunkPos {
    public final int x, z;
    public ChunkPos(int x, int z) { this.x = x; this.z = z; }
    public ChunkPos(BlockPos p) { this(p.getX() >> 4, p.getZ() >> 4); }
    public static long asLong(int x, int z) { return (long) x & 4294967295L | ((long) z & 4294967295L) << 32; }
    public int hashCode() { int i = 1664525 * x + 1013904223, j = 1664525 * (z ^ -559038737) + 1013904223; return i ^ j; }
    public boolean equals(Object o) { return this == o || (o instanceof ChunkPos && ((ChunkPos) o).x == x && ((ChunkPos) o).z == z); }
    public double getDistanceSq(Entity e) { double dx = x * 16 + 8 - e.posX, dz = z * 16 + 8 - e.posZ; return dx * dx + dz * dz; }
    public int getXStart() { return x << 4; }
    public int getZStart() { return z << 4; }
    public int getXEnd() { return (x << 4) + 15; }
    public int getZEnd() { return (z << 4) + 15; }
    public BlockPos getBlock(int bx, int y, int bz) { return new BlockPos((x << 4) + bx, y, (z << 4) + bz); }
    public String toString() { return "[" + x + ", " + z + "]"; }
}

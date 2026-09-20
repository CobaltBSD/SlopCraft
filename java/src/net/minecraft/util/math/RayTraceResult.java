/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.util.math;

import net.minecraft.entity.Entity;
import net.minecraft.util.EnumFacing;

public class RayTraceResult {
    public enum Type { MISS, BLOCK, ENTITY }
    private BlockPos blockPos;
    public Type typeOfHit;
    public EnumFacing sideHit;
    public Vec3d hitVec;
    public Entity entityHit;
    public int subHit = -1;
    public Object hitInfo;
    public RayTraceResult(Vec3d hit, EnumFacing side, BlockPos pos) { this(Type.BLOCK, hit, side, pos); }
    public RayTraceResult(Vec3d hit, EnumFacing side) { this(Type.BLOCK, hit, side, BlockPos.ORIGIN); }
    public RayTraceResult(Entity e) { this(e, new Vec3d(e.posX, e.posY, e.posZ)); }
    public RayTraceResult(Type type, Vec3d hit, EnumFacing side, BlockPos pos) { typeOfHit = type; blockPos = pos; sideHit = side; hitVec = new Vec3d(hit.x, hit.y, hit.z); }
    public RayTraceResult(Entity e, Vec3d hit) { typeOfHit = Type.ENTITY; entityHit = e; hitVec = hit; }
    public BlockPos getBlockPos() { return blockPos; }
    public String toString() { return "HitResult{type=" + typeOfHit + ", blockpos=" + blockPos + ", f=" + sideHit + ", pos=" + hitVec + ", entity=" + entityHit + '}'; }
}

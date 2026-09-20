/* Minecraft 1.12.2 API, written from scratch for SlopCraft. Indices follow vanilla (down, up, north, south, west,
 * east), which is also the engine's Facing order. */
package net.minecraft.util;

import java.util.*;
import com.google.common.base.Predicate;
import com.google.common.collect.Iterators;
import net.minecraft.entity.EntityLivingBase;
import net.minecraft.util.math.BlockPos;
import net.minecraft.util.math.MathHelper;
import net.minecraft.util.math.Vec3i;

public enum EnumFacing implements IStringSerializable {
    DOWN(0, 1, -1, "down", AxisDirection.NEGATIVE, Axis.Y, new Vec3i(0, -1, 0)),
    UP(1, 0, -1, "up", AxisDirection.POSITIVE, Axis.Y, new Vec3i(0, 1, 0)),
    NORTH(2, 3, 2, "north", AxisDirection.NEGATIVE, Axis.Z, new Vec3i(0, 0, -1)),
    SOUTH(3, 2, 0, "south", AxisDirection.POSITIVE, Axis.Z, new Vec3i(0, 0, 1)),
    WEST(4, 5, 1, "west", AxisDirection.NEGATIVE, Axis.X, new Vec3i(-1, 0, 0)),
    EAST(5, 4, 3, "east", AxisDirection.POSITIVE, Axis.X, new Vec3i(1, 0, 0));

    private final int index, opposite, horizontalIndex;
    private final String name;
    private final Axis axis;
    private final AxisDirection axisDirection;
    private final Vec3i directionVec;
    public static final EnumFacing[] VALUES = new EnumFacing[6];
    public static final EnumFacing[] HORIZONTALS = new EnumFacing[4];
    private static final Map<String, EnumFacing> NAME_LOOKUP = new HashMap<>();

    static {
        for (EnumFacing f : values()) {
            VALUES[f.index] = f;
            if (f.getAxis().isHorizontal()) HORIZONTALS[f.horizontalIndex] = f;
            NAME_LOOKUP.put(f.name, f);
        }
    }

    EnumFacing(int index, int opposite, int horizontalIndex, String name, AxisDirection dir, Axis axis, Vec3i vec) {
        this.index = index; this.opposite = opposite; this.horizontalIndex = horizontalIndex; this.name = name;
        this.axis = axis; this.axisDirection = dir; this.directionVec = vec;
    }

    public int getIndex() { return index; }
    public int getHorizontalIndex() { return horizontalIndex; }
    public AxisDirection getAxisDirection() { return axisDirection; }
    public EnumFacing getOpposite() { return byIndex(opposite); }
    public EnumFacing rotateAround(Axis a) {
        switch (a) {
            case X: return this == WEST || this == EAST ? this : rotateX();
            case Y: return this == UP || this == DOWN ? this : rotateY();
            default: return this == NORTH || this == SOUTH ? this : rotateZ();
        }
    }
    private EnumFacing rotateX() { switch (this) { case NORTH: return DOWN; case DOWN: return SOUTH; case SOUTH: return UP; case UP: return NORTH; default: throw new IllegalStateException("Unable to get X-rotated facing of " + this); } }
    private EnumFacing rotateZ() { switch (this) { case EAST: return DOWN; case DOWN: return WEST; case WEST: return UP; case UP: return EAST; default: throw new IllegalStateException("Unable to get Z-rotated facing of " + this); } }
    public EnumFacing rotateY() { switch (this) { case NORTH: return EAST; case EAST: return SOUTH; case SOUTH: return WEST; case WEST: return NORTH; default: throw new IllegalStateException("Unable to get Y-rotated facing of " + this); } }
    public EnumFacing rotateYCCW() { switch (this) { case NORTH: return WEST; case EAST: return NORTH; case SOUTH: return EAST; case WEST: return SOUTH; default: throw new IllegalStateException("Unable to get CCW facing of " + this); } }
    public int getXOffset() { return axis == Axis.X ? axisDirection.getOffset() : 0; }
    public int getYOffset() { return axis == Axis.Y ? axisDirection.getOffset() : 0; }
    public int getZOffset() { return axis == Axis.Z ? axisDirection.getOffset() : 0; }
    public String getName2() { return name; }
    public Axis getAxis() { return axis; }
    public static EnumFacing byName(String n) { return n == null ? null : NAME_LOOKUP.get(n.toLowerCase(Locale.ROOT)); }
    public static EnumFacing byIndex(int i) { return VALUES[MathHelper.abs(i % VALUES.length)]; }
    public static EnumFacing byHorizontalIndex(int i) { return HORIZONTALS[MathHelper.abs(i % HORIZONTALS.length)]; }
    public static EnumFacing fromAngle(double angle) { return byHorizontalIndex(MathHelper.floor(angle / 90.0D + 0.5D) & 3); }
    public float getHorizontalAngle() { return (float) ((horizontalIndex & 3) * 90); }
    public static EnumFacing random(Random r) { return values()[r.nextInt(values().length)]; }
    public static EnumFacing getFacingFromVector(float x, float y, float z) {
        EnumFacing best = NORTH;
        float max = Float.MIN_VALUE;
        for (EnumFacing f : values()) {
            float d = x * f.directionVec.getX() + y * f.directionVec.getY() + z * f.directionVec.getZ();
            if (d > max) { max = d; best = f; }
        }
        return best;
    }
    public String toString() { return name; }
    public String getName() { return name; }
    public static EnumFacing getFacingFromAxis(AxisDirection dir, Axis axis) {
        for (EnumFacing f : values()) if (f.getAxisDirection() == dir && f.getAxis() == axis) return f;
        throw new IllegalArgumentException("No such direction: " + dir + " " + axis);
    }
    public static EnumFacing getDirectionFromEntityLiving(BlockPos pos, EntityLivingBase placer) {
        if (Math.abs(placer.posX - (pos.getX() + 0.5F)) < 2.0D && Math.abs(placer.posZ - (pos.getZ() + 0.5F)) < 2.0D) {
            double eye = placer.posY + placer.getEyeHeight();
            if (eye - pos.getY() > 2.0D) return UP;
            if (pos.getY() - eye > 0.0D) return DOWN;
        }
        return placer.getHorizontalFacing().getOpposite();
    }
    public Vec3i getDirectionVec() { return directionVec; }

    public enum Axis implements Predicate<EnumFacing>, IStringSerializable {
        X("x", Plane.HORIZONTAL), Y("y", Plane.VERTICAL), Z("z", Plane.HORIZONTAL);
        private final String name;
        private final Plane plane;
        Axis(String n, Plane p) { name = n; plane = p; }
        public static Axis byName(String n) { for (Axis a : values()) if (a.name.equals(n)) return a; return null; }
        public String getName2() { return name; }
        public boolean isVertical() { return plane == Plane.VERTICAL; }
        public boolean isHorizontal() { return plane == Plane.HORIZONTAL; }
        public String toString() { return name; }
        public boolean apply(EnumFacing f) { return f != null && f.getAxis() == this; }
        public Plane getPlane() { return plane; }
        public String getName() { return name; }
    }

    public enum AxisDirection {
        POSITIVE(1, "Towards positive"), NEGATIVE(-1, "Towards negative");
        private final int offset;
        private final String description;
        AxisDirection(int o, String d) { offset = o; description = d; }
        public int getOffset() { return offset; }
        public String toString() { return description; }
    }

    public enum Plane implements Predicate<EnumFacing>, Iterable<EnumFacing> {
        HORIZONTAL, VERTICAL;
        public EnumFacing[] facings() {
            return this == HORIZONTAL ? new EnumFacing[]{NORTH, EAST, SOUTH, WEST} : new EnumFacing[]{UP, DOWN};
        }
        public EnumFacing random(Random r) { EnumFacing[] a = facings(); return a[r.nextInt(a.length)]; }
        public boolean apply(EnumFacing f) { return f != null && f.getAxis().getPlane() == this; }
        public Iterator<EnumFacing> iterator() { return Iterators.forArray(facings()); }
    }
}

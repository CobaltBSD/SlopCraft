/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.util;

public enum Mirror {
    NONE("no_mirror"), LEFT_RIGHT("mirror_left_right"), FRONT_BACK("mirror_front_back");
    private final String name;
    Mirror(String n) { name = n; }
    public int mirrorRotation(int rotation, int count) {
        int half = count / 2, r = rotation > half ? rotation - count : rotation;
        switch (this) {
            case FRONT_BACK: return (count - r) % count;
            case LEFT_RIGHT: return (half - r + count) % count;
            default: return rotation;
        }
    }
    public Rotation toRotation(EnumFacing f) {
        EnumFacing.Axis a = f.getAxis();
        return (this == LEFT_RIGHT && a == EnumFacing.Axis.Z) || (this == FRONT_BACK && a == EnumFacing.Axis.X) ? Rotation.CLOCKWISE_180 : Rotation.NONE;
    }
    public EnumFacing mirror(EnumFacing f) {
        switch (this) {
            case FRONT_BACK: return f == EnumFacing.WEST ? EnumFacing.EAST : f == EnumFacing.EAST ? EnumFacing.WEST : f;
            case LEFT_RIGHT: return f == EnumFacing.NORTH ? EnumFacing.SOUTH : f == EnumFacing.SOUTH ? EnumFacing.NORTH : f;
            default: return f;
        }
    }
}

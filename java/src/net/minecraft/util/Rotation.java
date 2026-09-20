/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.util;

public enum Rotation {
    NONE("rotate_0"), CLOCKWISE_90("rotate_90"), CLOCKWISE_180("rotate_180"), COUNTERCLOCKWISE_90("rotate_270");
    private final String name;
    Rotation(String n) { name = n; }
    public Rotation add(Rotation r) { return values()[(ordinal() + r.ordinal()) & 3]; }
    public EnumFacing rotate(EnumFacing f) {
        if (f.getAxis() == EnumFacing.Axis.Y) return f;
        switch (this) {
            case CLOCKWISE_90: return f.rotateY();
            case CLOCKWISE_180: return f.getOpposite();
            case COUNTERCLOCKWISE_90: return f.rotateYCCW();
            default: return f;
        }
    }
    public int rotate(int rotation, int positionCount) {
        switch (this) {
            case CLOCKWISE_90: return (rotation + positionCount / 4) % positionCount;
            case CLOCKWISE_180: return (rotation + positionCount / 2) % positionCount;
            case COUNTERCLOCKWISE_90: return (rotation + positionCount * 3 / 4) % positionCount;
            default: return rotation;
        }
    }
}

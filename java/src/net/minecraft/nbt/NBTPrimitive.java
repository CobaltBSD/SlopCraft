/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.nbt;

public abstract class NBTPrimitive extends NBTBase {
    protected NBTPrimitive() {}
    public abstract long getLong();
    public abstract int getInt();
    public abstract short getShort();
    public abstract byte getByte();
    public abstract double getDouble();
    public abstract float getFloat();
}

/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.nbt;

import java.io.*;
import net.minecraft.util.math.MathHelper;

public class NBTTagFloat extends NBTPrimitive {
    private float data;
    NBTTagFloat() {}
    public NBTTagFloat(float v) { data = v; }
    void write(DataOutput out) throws IOException { out.writeFloat(data); }
    void read(DataInput in, int depth, NBTSizeTracker t) throws IOException { t.read(96L); data = in.readFloat(); }
    public byte getId() { return 5; }
    public String toString() { return data + "f"; }
    public NBTTagFloat copy() { return new NBTTagFloat(data); }
    public boolean equals(Object o) { return super.equals(o) && data == ((NBTTagFloat) o).data; }
    public int hashCode() { return super.hashCode() ^ Float.floatToIntBits(data); }
    public long getLong() { return (long) data; }
    public int getInt() { return MathHelper.floor(data); }
    public short getShort() { return (short) (MathHelper.floor(data) & 65535); }
    public byte getByte() { return (byte) (MathHelper.floor(data) & 255); }
    public double getDouble() { return data; }
    public float getFloat() { return data; }
}

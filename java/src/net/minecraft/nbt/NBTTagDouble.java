/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.nbt;

import java.io.*;
import net.minecraft.util.math.MathHelper;

public class NBTTagDouble extends NBTPrimitive {
    private double data;
    NBTTagDouble() {}
    public NBTTagDouble(double v) { data = v; }
    void write(DataOutput out) throws IOException { out.writeDouble(data); }
    void read(DataInput in, int depth, NBTSizeTracker t) throws IOException { t.read(128L); data = in.readDouble(); }
    public byte getId() { return 6; }
    public String toString() { return data + "d"; }
    public NBTTagDouble copy() { return new NBTTagDouble(data); }
    public boolean equals(Object o) { return super.equals(o) && data == ((NBTTagDouble) o).data; }
    public int hashCode() { long l = Double.doubleToLongBits(data); return super.hashCode() ^ (int) (l ^ l >>> 32); }
    public long getLong() { return (long) Math.floor(data); }
    public int getInt() { return MathHelper.floor(data); }
    public short getShort() { return (short) (MathHelper.floor(data) & 65535); }
    public byte getByte() { return (byte) (MathHelper.floor(data) & 255); }
    public double getDouble() { return data; }
    public float getFloat() { return (float) data; }
}

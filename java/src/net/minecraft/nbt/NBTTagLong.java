/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.nbt;

import java.io.*;

public class NBTTagLong extends NBTPrimitive {
    private long data;
    NBTTagLong() {}
    public NBTTagLong(long v) { data = v; }
    void write(DataOutput out) throws IOException { out.writeLong(data); }
    void read(DataInput in, int depth, NBTSizeTracker t) throws IOException { t.read(128L); data = in.readLong(); }
    public byte getId() { return 4; }
    public String toString() { return data + "L"; }
    public NBTTagLong copy() { return new NBTTagLong(data); }
    public boolean equals(Object o) { return super.equals(o) && data == ((NBTTagLong) o).data; }
    public int hashCode() { return super.hashCode() ^ (int) (data ^ data >>> 32); }
    public long getLong() { return data; }
    public int getInt() { return (int) data; }
    public short getShort() { return (short) (data & 65535L); }
    public byte getByte() { return (byte) (data & 255L); }
    public double getDouble() { return data; }
    public float getFloat() { return data; }
}

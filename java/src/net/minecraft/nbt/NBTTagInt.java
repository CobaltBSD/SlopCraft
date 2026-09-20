/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.nbt;

import java.io.*;

public class NBTTagInt extends NBTPrimitive {
    private int data;
    NBTTagInt() {}
    public NBTTagInt(int v) { data = v; }
    void write(DataOutput out) throws IOException { out.writeInt(data); }
    void read(DataInput in, int depth, NBTSizeTracker t) throws IOException { t.read(96L); data = in.readInt(); }
    public byte getId() { return 3; }
    public String toString() { return String.valueOf(data); }
    public NBTTagInt copy() { return new NBTTagInt(data); }
    public boolean equals(Object o) { return super.equals(o) && data == ((NBTTagInt) o).data; }
    public int hashCode() { return super.hashCode() ^ data; }
    public long getLong() { return data; }
    public int getInt() { return data; }
    public short getShort() { return (short) (data & 65535); }
    public byte getByte() { return (byte) (data & 255); }
    public double getDouble() { return data; }
    public float getFloat() { return data; }
}

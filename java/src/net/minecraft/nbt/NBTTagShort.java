/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.nbt;

import java.io.*;

public class NBTTagShort extends NBTPrimitive {
    private short data;
    public NBTTagShort() {}
    public NBTTagShort(short v) { data = v; }
    void write(DataOutput out) throws IOException { out.writeShort(data); }
    void read(DataInput in, int depth, NBTSizeTracker t) throws IOException { t.read(80L); data = in.readShort(); }
    public byte getId() { return 2; }
    public String toString() { return data + "s"; }
    public NBTTagShort copy() { return new NBTTagShort(data); }
    public boolean equals(Object o) { return super.equals(o) && data == ((NBTTagShort) o).data; }
    public int hashCode() { return super.hashCode() ^ data; }
    public long getLong() { return data; }
    public int getInt() { return data; }
    public short getShort() { return data; }
    public byte getByte() { return (byte) (data & 255); }
    public double getDouble() { return data; }
    public float getFloat() { return data; }
}

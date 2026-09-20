/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.nbt;

import java.io.*;

public class NBTTagByte extends NBTPrimitive {
    private byte data;
    NBTTagByte() {}
    public NBTTagByte(byte v) { data = v; }
    void write(DataOutput out) throws IOException { out.writeByte(data); }
    void read(DataInput in, int depth, NBTSizeTracker t) throws IOException { t.read(72L); data = in.readByte(); }
    public byte getId() { return 1; }
    public String toString() { return data + "b"; }
    public NBTTagByte copy() { return new NBTTagByte(data); }
    public boolean equals(Object o) { return super.equals(o) && data == ((NBTTagByte) o).data; }
    public int hashCode() { return super.hashCode() ^ data; }
    public long getLong() { return data; }
    public int getInt() { return data; }
    public short getShort() { return data; }
    public byte getByte() { return data; }
    public double getDouble() { return data; }
    public float getFloat() { return data; }
}

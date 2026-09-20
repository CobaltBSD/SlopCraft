/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.nbt;

import java.io.*;
import java.util.Arrays;

public class NBTTagByteArray extends NBTBase {
    private byte[] data;
    NBTTagByteArray() {}
    public NBTTagByteArray(byte[] v) { data = v; }
    public NBTTagByteArray(java.util.List<Byte> l) { data = new byte[l.size()]; for (int i = 0; i < data.length; i++) data[i] = l.get(i); }
    void write(DataOutput out) throws IOException { out.writeInt(data.length); out.write(data); }
    void read(DataInput in, int depth, NBTSizeTracker t) throws IOException { t.read(192L); int n = in.readInt(); t.read(8L * n); data = new byte[n]; in.readFully(data); }
    public byte getId() { return 7; }
    public String toString() { StringBuilder b = new StringBuilder("[B;"); for (int i = 0; i < data.length; i++) { if (i > 0) b.append(','); b.append(data[i]).append('B'); } return b.append(']').toString(); }
    public NBTBase copy() { return new NBTTagByteArray(data.clone()); }
    public boolean equals(Object o) { return super.equals(o) && Arrays.equals(data, ((NBTTagByteArray) o).data); }
    public int hashCode() { return super.hashCode() ^ Arrays.hashCode(data); }
    public byte[] getByteArray() { return data; }
}

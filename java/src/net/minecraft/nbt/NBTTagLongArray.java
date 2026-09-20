/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.nbt;

import java.io.*;
import java.util.Arrays;

public class NBTTagLongArray extends NBTBase {
    private long[] data;
    NBTTagLongArray() {}
    public NBTTagLongArray(long[] v) { data = v; }
    public NBTTagLongArray(java.util.List<Long> l) { data = new long[l.size()]; for (int i = 0; i < data.length; i++) data[i] = l.get(i); }
    void write(DataOutput out) throws IOException { out.writeInt(data.length); for (long v : data) out.writeLong(v); }
    void read(DataInput in, int depth, NBTSizeTracker t) throws IOException { t.read(192L); int n = in.readInt(); t.read(64L * n); data = new long[n]; for (int i = 0; i < n; i++) data[i] = in.readLong(); }
    public byte getId() { return 12; }
    public String toString() { StringBuilder b = new StringBuilder("[L;"); for (int i = 0; i < data.length; i++) { if (i > 0) b.append(','); b.append(data[i]).append('L'); } return b.append(']').toString(); }
    public NBTTagLongArray copy() { return new NBTTagLongArray(data.clone()); }
    public boolean equals(Object o) { return super.equals(o) && Arrays.equals(data, ((NBTTagLongArray) o).data); }
    public int hashCode() { return super.hashCode() ^ Arrays.hashCode(data); }
}

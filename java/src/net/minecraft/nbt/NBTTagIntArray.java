/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.nbt;

import java.io.*;
import java.util.Arrays;

public class NBTTagIntArray extends NBTBase {
    private int[] intArray;
    NBTTagIntArray() {}
    public NBTTagIntArray(int[] v) { intArray = v; }
    public NBTTagIntArray(java.util.List<Integer> l) { intArray = new int[l.size()]; for (int i = 0; i < intArray.length; i++) intArray[i] = l.get(i); }
    void write(DataOutput out) throws IOException { out.writeInt(intArray.length); for (int v : intArray) out.writeInt(v); }
    void read(DataInput in, int depth, NBTSizeTracker t) throws IOException { t.read(192L); int n = in.readInt(); t.read(32L * n); intArray = new int[n]; for (int i = 0; i < n; i++) intArray[i] = in.readInt(); }
    public byte getId() { return 11; }
    public String toString() { StringBuilder b = new StringBuilder("[I;"); for (int i = 0; i < intArray.length; i++) { if (i > 0) b.append(','); b.append(intArray[i]); } return b.append(']').toString(); }
    public NBTTagIntArray copy() { return new NBTTagIntArray(intArray.clone()); }
    public boolean equals(Object o) { return super.equals(o) && Arrays.equals(intArray, ((NBTTagIntArray) o).intArray); }
    public int hashCode() { return super.hashCode() ^ Arrays.hashCode(intArray); }
    public int[] getIntArray() { return intArray; }
}

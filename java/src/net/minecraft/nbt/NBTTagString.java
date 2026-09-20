/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.nbt;

import java.io.*;

public class NBTTagString extends NBTBase {
    private String data;
    public NBTTagString() { data = ""; }
    public NBTTagString(String v) { if (v == null) throw new IllegalArgumentException("Empty string not allowed"); data = v; }
    void write(DataOutput out) throws IOException { out.writeUTF(data); }
    void read(DataInput in, int depth, NBTSizeTracker t) throws IOException { t.read(288L); data = in.readUTF(); t.read(16L * data.length()); }
    public byte getId() { return 8; }
    public String toString() { return quoteAndEscape(data); }
    public NBTTagString copy() { return new NBTTagString(data); }
    public boolean isEmpty() { return data.isEmpty(); }
    public boolean equals(Object o) { return super.equals(o) && data.equals(((NBTTagString) o).data); }
    public int hashCode() { return super.hashCode() ^ data.hashCode(); }
    public String getString() { return data; }
    public static String quoteAndEscape(String s) {
        StringBuilder b = new StringBuilder("\"");
        for (char c : s.toCharArray()) { if (c == '\\' || c == '"') b.append('\\'); b.append(c); }
        return b.append('"').toString();
    }
}

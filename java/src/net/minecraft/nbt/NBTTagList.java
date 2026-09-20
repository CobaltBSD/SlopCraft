/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.nbt;

import java.io.*;
import java.util.*;

public class NBTTagList extends NBTBase implements Iterable<NBTBase> {
    private List<NBTBase> tagList = new ArrayList<>();
    private byte tagType = 0;
    void write(DataOutput out) throws IOException {
        tagType = tagList.isEmpty() ? 0 : tagList.get(0).getId();
        out.writeByte(tagType);
        out.writeInt(tagList.size());
        for (NBTBase b : tagList) b.write(out);
    }
    void read(DataInput in, int depth, NBTSizeTracker t) throws IOException {
        t.read(296L);
        if (depth > 512) throw new RuntimeException("Tried to read NBT tag with too high complexity, depth > 512");
        tagType = in.readByte();
        int n = in.readInt();
        if (tagType == 0 && n > 0) throw new RuntimeException("Missing type on ListTag");
        t.read(32L * n);
        tagList = new ArrayList<>(n);
        for (int i = 0; i < n; i++) { NBTBase b = NBTBase.create(tagType); b.read(in, depth + 1, t); tagList.add(b); }
    }
    public byte getId() { return 9; }
    public String toString() { StringBuilder b = new StringBuilder("["); for (int i = 0; i < tagList.size(); i++) { if (i > 0) b.append(','); b.append(tagList.get(i)); } return b.append(']').toString(); }
    public void appendTag(NBTBase b) {
        if (b.getId() == 0) { slopcraft.forge.Host.log(1, "Invalid TagEnd added to ListTag"); return; }
        if (tagType == 0) tagType = b.getId();
        else if (tagType != b.getId()) { slopcraft.forge.Host.log(1, "Adding mismatching tag types to tag list"); return; }
        tagList.add(b);
    }
    public void set(int i, NBTBase b) {
        if (b.getId() == 0) return;
        if (i < 0 || i >= tagList.size()) return;
        if (tagType == 0) tagType = b.getId();
        else if (tagType != b.getId()) return;
        tagList.set(i, b);
    }
    public NBTBase removeTag(int i) { return tagList.remove(i); }
    public boolean isEmpty() { return tagList.isEmpty(); }
    public NBTTagCompound getCompoundTagAt(int i) { if (i >= 0 && i < tagList.size()) { NBTBase b = tagList.get(i); if (b.getId() == 10) return (NBTTagCompound) b; } return new NBTTagCompound(); }
    public int getIntAt(int i) { if (i >= 0 && i < tagList.size()) { NBTBase b = tagList.get(i); if (b.getId() == 3) return ((NBTTagInt) b).getInt(); } return 0; }
    public int[] getIntArrayAt(int i) { if (i >= 0 && i < tagList.size()) { NBTBase b = tagList.get(i); if (b.getId() == 11) return ((NBTTagIntArray) b).getIntArray(); } return new int[0]; }
    public double getDoubleAt(int i) { if (i >= 0 && i < tagList.size()) { NBTBase b = tagList.get(i); if (b.getId() == 6) return ((NBTTagDouble) b).getDouble(); } return 0.0D; }
    public float getFloatAt(int i) { if (i >= 0 && i < tagList.size()) { NBTBase b = tagList.get(i); if (b.getId() == 5) return ((NBTTagFloat) b).getFloat(); } return 0.0F; }
    public String getStringTagAt(int i) { if (i >= 0 && i < tagList.size()) { NBTBase b = tagList.get(i); return b.getId() == 8 ? ((NBTTagString) b).getString() : b.toString(); } return ""; }
    public NBTBase get(int i) { return i >= 0 && i < tagList.size() ? tagList.get(i) : new NBTTagEnd(); }
    public int tagCount() { return tagList.size(); }
    public NBTTagList copy() { NBTTagList l = new NBTTagList(); l.tagType = tagType; for (NBTBase b : tagList) l.tagList.add(b.copy()); return l; }
    public boolean equals(Object o) { return super.equals(o) && tagType == ((NBTTagList) o).tagType && tagList.equals(((NBTTagList) o).tagList); }
    public int hashCode() { return super.hashCode() ^ tagList.hashCode(); }
    public int getTagType() { return tagType; }
    public Iterator<NBTBase> iterator() { return tagList.iterator(); }
}

/* Minecraft 1.12.2 API, written from scratch for SlopCraft (a HashMap like vanilla, so key order on disk matches). */
package net.minecraft.nbt;

import java.io.*;
import java.util.*;

public class NBTTagCompound extends NBTBase {
    private final Map<String, NBTBase> tagMap = new HashMap<>();
    void write(DataOutput out) throws IOException {
        for (Map.Entry<String, NBTBase> e : tagMap.entrySet()) {
            NBTBase b = e.getValue();
            out.writeByte(b.getId());
            if (b.getId() != 0) { out.writeUTF(e.getKey()); b.write(out); }
        }
        out.writeByte(0);
    }
    void read(DataInput in, int depth, NBTSizeTracker t) throws IOException {
        t.read(384L);
        if (depth > 512) throw new RuntimeException("Tried to read NBT tag with too high complexity, depth > 512");
        tagMap.clear();
        byte id;
        while ((id = in.readByte()) != 0) {
            String key = in.readUTF();
            t.read(224L + 16L * key.length());
            NBTBase b = NBTBase.create(id);
            if (b == null) throw new IOException("bad NBT tag type " + id);
            b.read(in, depth + 1, t);
            if (tagMap.put(key, b) != null) t.read(288L);
        }
    }
    public Set<String> getKeySet() { return tagMap.keySet(); }
    public byte getId() { return 10; }
    public int getSize() { return tagMap.size(); }
    public void setTag(String k, NBTBase v) { if (v == null) throw new IllegalArgumentException("Invalid null NBT value with key " + k); tagMap.put(k, v); }
    public void setByte(String k, byte v) { tagMap.put(k, new NBTTagByte(v)); }
    public void setShort(String k, short v) { tagMap.put(k, new NBTTagShort(v)); }
    public void setInteger(String k, int v) { tagMap.put(k, new NBTTagInt(v)); }
    public void setLong(String k, long v) { tagMap.put(k, new NBTTagLong(v)); }
    public void setUniqueId(String k, UUID v) { setLong(k + "Most", v.getMostSignificantBits()); setLong(k + "Least", v.getLeastSignificantBits()); }
    public UUID getUniqueId(String k) { return new UUID(getLong(k + "Most"), getLong(k + "Least")); }
    public boolean hasUniqueId(String k) { return hasKey(k + "Most", 99) && hasKey(k + "Least", 99); }
    public void setFloat(String k, float v) { tagMap.put(k, new NBTTagFloat(v)); }
    public void setDouble(String k, double v) { tagMap.put(k, new NBTTagDouble(v)); }
    public void setString(String k, String v) { tagMap.put(k, new NBTTagString(v)); }
    public void setByteArray(String k, byte[] v) { tagMap.put(k, new NBTTagByteArray(v)); }
    public void setIntArray(String k, int[] v) { tagMap.put(k, new NBTTagIntArray(v)); }
    public void setBoolean(String k, boolean v) { setByte(k, (byte) (v ? 1 : 0)); }
    public NBTBase getTag(String k) { return tagMap.get(k); }
    public byte getTagId(String k) { NBTBase b = tagMap.get(k); return b == null ? 0 : b.getId(); }
    public boolean hasKey(String k) { return tagMap.containsKey(k); }
    public boolean hasKey(String k, int type) {
        int id = getTagId(k);
        if (id == type) return true;
        if (type != 99) return false;
        return id == 1 || id == 2 || id == 3 || id == 4 || id == 5 || id == 6;
    }
    public byte getByte(String k) { try { if (hasKey(k, 99)) return ((NBTPrimitive) tagMap.get(k)).getByte(); } catch (ClassCastException ignored) {} return 0; }
    public short getShort(String k) { try { if (hasKey(k, 99)) return ((NBTPrimitive) tagMap.get(k)).getShort(); } catch (ClassCastException ignored) {} return 0; }
    public int getInteger(String k) { try { if (hasKey(k, 99)) return ((NBTPrimitive) tagMap.get(k)).getInt(); } catch (ClassCastException ignored) {} return 0; }
    public long getLong(String k) { try { if (hasKey(k, 99)) return ((NBTPrimitive) tagMap.get(k)).getLong(); } catch (ClassCastException ignored) {} return 0L; }
    public float getFloat(String k) { try { if (hasKey(k, 99)) return ((NBTPrimitive) tagMap.get(k)).getFloat(); } catch (ClassCastException ignored) {} return 0.0F; }
    public double getDouble(String k) { try { if (hasKey(k, 99)) return ((NBTPrimitive) tagMap.get(k)).getDouble(); } catch (ClassCastException ignored) {} return 0.0D; }
    public String getString(String k) { try { if (hasKey(k, 8)) return ((NBTTagString) tagMap.get(k)).getString(); } catch (ClassCastException ignored) {} return ""; }
    public byte[] getByteArray(String k) { if (hasKey(k, 7)) return ((NBTTagByteArray) tagMap.get(k)).getByteArray(); return new byte[0]; }
    public int[] getIntArray(String k) { if (hasKey(k, 11)) return ((NBTTagIntArray) tagMap.get(k)).getIntArray(); return new int[0]; }
    public NBTTagCompound getCompoundTag(String k) { if (hasKey(k, 10)) return (NBTTagCompound) tagMap.get(k); return new NBTTagCompound(); }
    public NBTTagList getTagList(String k, int type) {
        if (getTagId(k) == 9) {
            NBTTagList l = (NBTTagList) tagMap.get(k);
            if (!l.isEmpty() && l.getTagType() != type) return new NBTTagList();
            return l;
        }
        return new NBTTagList();
    }
    public boolean getBoolean(String k) { return getByte(k) != 0; }
    public void removeTag(String k) { tagMap.remove(k); }
    public String toString() {
        StringBuilder b = new StringBuilder("{");
        List<String> keys = new ArrayList<>(tagMap.keySet());
        Collections.sort(keys);
        for (String k : keys) {
            if (b.length() != 1) b.append(',');
            b.append(handleEscape(k)).append(':').append(tagMap.get(k));
        }
        return b.append('}').toString();
    }
    public boolean isEmpty() { return tagMap.isEmpty(); }
    public NBTTagCompound copy() { NBTTagCompound c = new NBTTagCompound(); for (Map.Entry<String, NBTBase> e : tagMap.entrySet()) c.setTag(e.getKey(), e.getValue().copy()); return c; }
    public boolean equals(Object o) { return super.equals(o) && Objects.equals(tagMap.entrySet(), ((NBTTagCompound) o).tagMap.entrySet()); }
    public int hashCode() { return super.hashCode() ^ tagMap.hashCode(); }
    public void merge(NBTTagCompound other) {
        for (String k : other.tagMap.keySet()) {
            NBTBase b = other.tagMap.get(k);
            if (b.getId() == 10 && hasKey(k, 10)) getCompoundTag(k).merge((NBTTagCompound) b);
            else setTag(k, b.copy());
        }
    }
    protected static String handleEscape(String s) { return s.matches("[A-Za-z0-9._+-]+") ? s : NBTTagString.quoteAndEscape(s); }

    /* SlopCraft: the named-root binary form the engine exchanges (nbt_serialize / nbt_parse) */
    public byte[] sc_toBytes() {
        try {
            ByteArrayOutputStream bo = new ByteArrayOutputStream();
            DataOutputStream out = new DataOutputStream(bo);
            out.writeByte(10);
            out.writeUTF("");
            write(out);
            return bo.toByteArray();
        } catch (IOException e) { throw new UncheckedIOException(e); }
    }
    public static NBTTagCompound sc_fromBytes(byte[] b) {
        if (b == null || b.length == 0) return null;
        try {
            DataInputStream in = new DataInputStream(new ByteArrayInputStream(b));
            if (in.readByte() != 10) return null;
            in.readUTF();
            NBTTagCompound c = new NBTTagCompound();
            c.read(in, 0, NBTSizeTracker.INFINITE);
            return c;
        } catch (IOException e) { throw new UncheckedIOException(e); }
    }
}

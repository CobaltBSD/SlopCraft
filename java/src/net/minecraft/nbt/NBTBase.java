/* Minecraft 1.12.2 API, written from scratch for SlopCraft. The binary form is the standard NBT format, which the
 * engine's nbt.c reads and writes too; compounds cross the JNI boundary as bytes. */
package net.minecraft.nbt;

import java.io.*;

public abstract class NBTBase {
    public static final String[] NBT_TYPES = {"END", "BYTE", "SHORT", "INT", "LONG", "FLOAT", "DOUBLE", "BYTE[]", "STRING", "LIST", "COMPOUND", "INT[]", "LONG[]"};
    abstract void write(DataOutput out) throws IOException;
    abstract void read(DataInput in, int depth, NBTSizeTracker tracker) throws IOException;
    public abstract String toString();
    public abstract byte getId();
    protected NBTBase() {}
    protected static NBTBase create(byte id) {
        switch (id) {
            case 0: return new NBTTagEnd();
            case 1: return new NBTTagByte();
            case 2: return new NBTTagShort();
            case 3: return new NBTTagInt();
            case 4: return new NBTTagLong();
            case 5: return new NBTTagFloat();
            case 6: return new NBTTagDouble();
            case 7: return new NBTTagByteArray();
            case 11: return new NBTTagIntArray();
            case 12: return new NBTTagLongArray();
            case 8: return new NBTTagString();
            case 9: return new NBTTagList();
            case 10: return new NBTTagCompound();
            default: return null;
        }
    }
    public static String getTypeName(int id) {
        switch (id) {
            case 0: return "TAG_End"; case 1: return "TAG_Byte"; case 2: return "TAG_Short"; case 3: return "TAG_Int";
            case 4: return "TAG_Long"; case 5: return "TAG_Float"; case 6: return "TAG_Double"; case 7: return "TAG_Byte_Array";
            case 8: return "TAG_String"; case 9: return "TAG_List"; case 10: return "TAG_Compound"; case 11: return "TAG_Int_Array";
            case 12: return "TAG_Long_Array"; case 99: return "Any Numeric Tag"; default: return "UNKNOWN";
        }
    }
    public abstract NBTBase copy();
    public boolean isEmpty() { return false; }
    public boolean equals(Object o) { return o instanceof NBTBase && getId() == ((NBTBase) o).getId(); }
    public int hashCode() { return getId(); }
    protected String getString() { return toString(); }
}

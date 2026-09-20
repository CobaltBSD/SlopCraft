/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.nbt;

import java.io.*;

public class NBTTagEnd extends NBTBase {
    void read(DataInput in, int depth, NBTSizeTracker t) throws IOException { t.read(64L); }
    void write(DataOutput out) throws IOException {}
    public byte getId() { return 0; }
    public String toString() { return "END"; }
    public NBTTagEnd copy() { return new NBTTagEnd(); }
}

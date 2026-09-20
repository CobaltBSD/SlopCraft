/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.nbt;

import java.io.*;
import java.util.zip.*;

public class CompressedStreamTools {
    public static NBTTagCompound readCompressed(InputStream is) throws IOException {
        try (DataInputStream in = new DataInputStream(new BufferedInputStream(new GZIPInputStream(is)))) { return read(in, NBTSizeTracker.INFINITE); }
    }
    public static void writeCompressed(NBTTagCompound c, OutputStream os) throws IOException {
        try (DataOutputStream out = new DataOutputStream(new BufferedOutputStream(new GZIPOutputStream(os)))) { write(c, out); }
    }
    public static void safeWrite(NBTTagCompound c, File f) throws IOException {
        File tmp = new File(f.getAbsolutePath() + "_tmp");
        if (tmp.exists()) tmp.delete();
        write(c, tmp);
        if (f.exists()) f.delete();
        if (f.exists()) throw new IOException("Failed to delete " + f);
        tmp.renameTo(f);
    }
    public static void write(NBTTagCompound c, File f) throws IOException { try (DataOutputStream out = new DataOutputStream(new FileOutputStream(f))) { write(c, out); } }
    public static NBTTagCompound read(File f) throws IOException { if (!f.exists()) return null; try (DataInputStream in = new DataInputStream(new FileInputStream(f))) { return read(in, NBTSizeTracker.INFINITE); } }
    public static NBTTagCompound read(DataInputStream in) throws IOException { return read(in, NBTSizeTracker.INFINITE); }
    public static NBTTagCompound read(DataInput in, NBTSizeTracker t) throws IOException {
        byte id = in.readByte();
        if (id == 0) return new NBTTagCompound();
        in.readUTF();
        NBTBase b = NBTBase.create(id);
        b.read(in, 0, t);
        if (b instanceof NBTTagCompound) return (NBTTagCompound) b;
        throw new IOException("Root tag must be a named compound tag");
    }
    public static void write(NBTTagCompound c, DataOutput out) throws IOException { out.writeByte(10); out.writeUTF(""); c.write(out); }
    public static void sc_writeTag(NBTBase b, DataOutput out) throws IOException { out.writeByte(b.getId()); if (b.getId() != 0) { out.writeUTF(""); b.write(out); } }
}

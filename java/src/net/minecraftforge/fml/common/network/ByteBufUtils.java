/* Forge 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraftforge.fml.common.network;

import io.netty.buffer.ByteBuf;
import java.nio.charset.StandardCharsets;
import net.minecraft.item.ItemStack;
import net.minecraft.nbt.NBTTagCompound;
import net.minecraft.network.PacketBuffer;

public class ByteBufUtils {
    public static int varIntByteCount(int toCount) { int n = 1; while ((toCount & -128) != 0) { n++; toCount >>>= 7; } return n; }
    public static int readVarInt(ByteBuf buf, int maxSize) {
        int value = 0, size = 0, b;
        while (((b = buf.readByte()) & 0x80) == 0x80) {
            value |= (b & 0x7F) << (size++ * 7);
            if (size > maxSize) throw new IllegalArgumentException("VarInt too big");
        }
        return value | ((b & 0x7F) << (size * 7));
    }
    public static int readVarShort(ByteBuf buf) {
        int low = buf.readUnsignedShort(), high = 0;
        if ((low & 0x8000) != 0) { low &= 0x7FFF; high = buf.readUnsignedByte(); }
        return ((high & 0xFF) << 15) | low;
    }
    public static void writeVarShort(ByteBuf buf, int toWrite) {
        int low = toWrite & 0x7FFF, high = (toWrite & 0x7F8000) >> 15;
        if (high != 0) low |= 0x8000;
        buf.writeShort(low);
        if (high != 0) buf.writeByte(high);
    }
    public static void writeVarInt(ByteBuf to, int toWrite, int maxSize) {
        while ((toWrite & -128) != 0) { to.writeByte(toWrite & 127 | 128); toWrite >>>= 7; }
        to.writeByte(toWrite);
    }
    public static String readUTF8String(ByteBuf from) {
        int len = readVarInt(from, 2);
        byte[] b = new byte[len];
        from.readBytes(b);
        return new String(b, StandardCharsets.UTF_8);
    }
    public static void writeUTF8String(ByteBuf to, String string) {
        byte[] b = string.getBytes(StandardCharsets.UTF_8);
        writeVarInt(to, b.length, 2);
        to.writeBytes(b);
    }
    public static void writeItemStack(ByteBuf to, ItemStack stack) { new PacketBuffer(to).writeItemStack(stack); }
    public static ItemStack readItemStack(ByteBuf from) {
        try { return new PacketBuffer(from).readItemStack(); } catch (java.io.IOException e) { throw new RuntimeException(e); }
    }
    public static void writeTag(ByteBuf to, NBTTagCompound tag) { new PacketBuffer(to).writeCompoundTag(tag); }
    public static NBTTagCompound readTag(ByteBuf from) {
        try { return new PacketBuffer(from).readCompoundTag(); } catch (java.io.IOException e) { throw new RuntimeException(e); }
    }
    public static String getContentDump(ByteBuf buffer) { return buffer.toString(); }
}

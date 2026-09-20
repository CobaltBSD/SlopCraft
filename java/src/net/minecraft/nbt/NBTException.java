/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.nbt;

public class NBTException extends Exception {
    public NBTException(String msg, String json, int pos) { super(msg + " at: " + json.substring(0, Math.min(json.length(), Math.max(0, pos))) + "<--[HERE]"); }
}

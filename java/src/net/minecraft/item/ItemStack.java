/* Minecraft 1.12.2 API, written from scratch for SlopCraft - PLACEHOLDER.
 *
 * The real ItemStack is an (Item, count, metadata, NBTTagCompound) tuple with a hundred methods on it, and it needs
 * net.minecraft.item.Item, which this shim does not have yet. It exists here only so the classes that mention an
 * ItemStack in a signature - FMLInterModComms above all - compile; nothing constructs one and nothing crosses to
 * the C side. See docs/manual/ch/19-forge.tex. */
package net.minecraft.item;

import net.minecraft.nbt.NBTTagCompound;

public final class ItemStack {
    public static final ItemStack EMPTY = new ItemStack();
    private int count;
    private int meta;
    private NBTTagCompound tag;

    private ItemStack() {}

    public boolean isEmpty() { return this == EMPTY || count <= 0; }
    public int getCount() { return count; }
    public void setCount(int n) { count = n; }
    public int getMetadata() { return meta; }
    public NBTTagCompound getTagCompound() { return tag; }
    public void setTagCompound(NBTTagCompound t) { tag = t; }
    public boolean hasTagCompound() { return tag != null; }
    public String toString() { return isEmpty() ? "ItemStack.EMPTY" : count + "x<unbridged item>"; }
}

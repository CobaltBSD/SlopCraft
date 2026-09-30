/* The screen's server half: three rows of slots over an inventory the mod owns, plus the player's own. */
package com.example.coppercraft;

import net.minecraft.entity.player.EntityPlayer;
import net.minecraft.entity.player.InventoryPlayer;
import net.minecraft.inventory.Container;
import net.minecraft.inventory.IInventory;
import net.minecraft.inventory.InventoryBasic;
import net.minecraft.inventory.Slot;
import net.minecraft.item.ItemStack;

public class ContainerCopperForge extends Container {
    public static final int ROWS = 3;
    /* One inventory for the whole mod, like an ender chest: per-position storage would need a tile entity. */
    public static final IInventory STORAGE = new InventoryBasic("container.coppercraft.forge", false, ROWS * 9);

    public ContainerCopperForge(InventoryPlayer player) {
        for (int r = 0; r < ROWS; r++)
            for (int i = 0; i < 9; i++)
                this.addSlotToContainer(new Slot(STORAGE, i + r * 9, 8 + i * 18, 18 + r * 18));
        /* the player's inventory sits under the mod's rows exactly as ContainerChest puts it for this many rows */
        int off = (ROWS - 4) * 18;
        for (int r = 0; r < 3; r++)
            for (int i = 0; i < 9; i++)
                this.addSlotToContainer(new Slot(player, i + (r + 1) * 9, 8 + i * 18, 103 + r * 18 + off));
        for (int i = 0; i < 9; i++)
            this.addSlotToContainer(new Slot(player, i, 8 + i * 18, 161 + off));
    }

    @Override
    public boolean canInteractWith(EntityPlayer player) { return true; }

    @Override
    public ItemStack transferStackInSlot(EntityPlayer player, int index) {
        Slot slot = this.inventorySlots.get(index);
        if (slot == null || !slot.getHasStack()) return ItemStack.EMPTY;
        ItemStack in = slot.getStack();
        ItemStack copy = in.copy();
        int own = ROWS * 9;
        if (index < own) {
            if (!this.mergeItemStack(in, own, this.inventorySlots.size(), true)) return ItemStack.EMPTY;
        } else if (!this.mergeItemStack(in, 0, own, false)) {
            return ItemStack.EMPTY;
        }
        if (in.isEmpty()) slot.putStack(ItemStack.EMPTY);
        else slot.onSlotChanged();
        return copy;
    }

    @Override
    public void detectAndSendChanges() {
        super.detectAndSendChanges();
        /* where a machine would do its work; the Lua mod's on_click is this same point */
    }
}

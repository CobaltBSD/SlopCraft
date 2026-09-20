/* Forge 1.12.2 API (FML player events), written from scratch for SlopCraft. */
package net.minecraftforge.fml.common.gameevent;

import net.minecraft.entity.item.EntityItem;
import net.minecraft.entity.player.EntityPlayer;
import net.minecraft.inventory.IInventory;
import net.minecraft.item.ItemStack;
import net.minecraftforge.fml.common.eventhandler.Event;

public class PlayerEvent extends Event {
    public final EntityPlayer player;
    private PlayerEvent(EntityPlayer player) { this.player = player; }

    public static class ItemPickupEvent extends PlayerEvent {
        private final ItemStack stack;
        private final EntityItem originalEntity;
        public ItemPickupEvent(EntityPlayer player, EntityItem entPickedUp, ItemStack stack) { super(player); this.originalEntity = entPickedUp; this.stack = stack; }
        public ItemStack getStack() { return stack; }
        public EntityItem getOriginalEntity() { return originalEntity; }
    }
    public static class ItemCraftedEvent extends PlayerEvent {
        public final ItemStack crafting;
        public final IInventory craftMatrix;
        public ItemCraftedEvent(EntityPlayer player, ItemStack crafting, IInventory craftMatrix) { super(player); this.crafting = crafting; this.craftMatrix = craftMatrix; }
    }
    public static class ItemSmeltedEvent extends PlayerEvent {
        public final ItemStack smelting;
        public ItemSmeltedEvent(EntityPlayer player, ItemStack crafting) { super(player); this.smelting = crafting; }
    }
    public static class PlayerLoggedInEvent extends PlayerEvent {
        public PlayerLoggedInEvent(EntityPlayer player) { super(player); }
    }
    public static class PlayerLoggedOutEvent extends PlayerEvent {
        public PlayerLoggedOutEvent(EntityPlayer player) { super(player); }
    }
    public static class PlayerRespawnEvent extends PlayerEvent {
        private final boolean endConquered;
        public PlayerRespawnEvent(EntityPlayer player, boolean endConquered) { super(player); this.endConquered = endConquered; }
        public boolean isEndConquered() { return endConquered; }
    }
    public static class PlayerChangedDimensionEvent extends PlayerEvent {
        public final int fromDim, toDim;
        public PlayerChangedDimensionEvent(EntityPlayer player, int fromDim, int toDim) { super(player); this.fromDim = fromDim; this.toDim = toDim; }
    }
}

/* Forge 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraftforge.fml.common.network;

import net.minecraft.entity.player.EntityPlayer;
import net.minecraft.world.World;

public interface IGuiHandler {
    Object getServerGuiElement(int ID, EntityPlayer player, World world, int x, int y, int z);
    Object getClientGuiElement(int ID, EntityPlayer player, World world, int x, int y, int z);
}

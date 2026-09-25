/* IGuiHandler: FML asks for the Container on the server and the GuiContainer on the client, for the id the mod
 * passed to EntityPlayer.openGui. */
package com.example.coppercraft;

import net.minecraft.entity.player.EntityPlayer;
import net.minecraft.world.World;
import net.minecraftforge.fml.common.network.IGuiHandler;

public class GuiHandler implements IGuiHandler {
    @Override
    public Object getServerGuiElement(int id, EntityPlayer player, World world, int x, int y, int z) {
        return id == Coppercraft.GUI_FORGE ? new ContainerCopperForge(player.inventory) : null;
    }

    @Override
    public Object getClientGuiElement(int id, EntityPlayer player, World world, int x, int y, int z) {
        return id == Coppercraft.GUI_FORGE ? new GuiCopperForge(player.inventory) : null;
    }
}

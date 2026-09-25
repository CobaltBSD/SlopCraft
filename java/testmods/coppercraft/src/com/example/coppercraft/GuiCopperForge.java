/* The screen's client half: vanilla's generic_54 background with the mod's title over it. */
package com.example.coppercraft;

import net.minecraft.client.gui.inventory.GuiContainer;
import net.minecraft.client.renderer.GlStateManager;
import net.minecraft.client.resources.I18n;
import net.minecraft.entity.player.InventoryPlayer;
import net.minecraft.util.ResourceLocation;

public class GuiCopperForge extends GuiContainer {
    private static final ResourceLocation TEXTURE =
            new ResourceLocation("textures/gui/container/generic_54.png");

    public GuiCopperForge(InventoryPlayer player) {
        super(new ContainerCopperForge(player));
        this.ySize = 114 + ContainerCopperForge.ROWS * 18;
    }

    @Override
    protected void drawGuiContainerForegroundLayer(int mouseX, int mouseY) {
        this.fontRenderer.drawString(I18n.format("container.coppercraft.forge.name"), 8, 6, 0x404040);
        this.fontRenderer.drawString(I18n.format("container.inventory"), 8, this.ySize - 96 + 2, 0x404040);
    }

    @Override
    protected void drawGuiContainerBackgroundLayer(float partialTicks, int mouseX, int mouseY) {
        GlStateManager.color(1.0F, 1.0F, 1.0F, 1.0F);
        this.mc.getTextureManager().bindTexture(TEXTURE);
        int left = (this.width - this.xSize) / 2, top = (this.height - this.ySize) / 2;
        this.drawTexturedModalRect(left, top, 0, 0, this.xSize, ContainerCopperForge.ROWS * 18 + 17);
        this.drawTexturedModalRect(left, top + ContainerCopperForge.ROWS * 18 + 17, 0, 126, this.xSize, 96);
    }
}

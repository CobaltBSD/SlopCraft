/* The copper beacon: the sample's tile entity, and everything a mod does with one.
 *
 *  - BlockCopperBeacon carries a TileEntityCopperBeacon (hasTileEntity / createTileEntity).
 *  - The tile entity ticks (ITickable) on both sides: the server counts its charge, saves it (writeToNBT /
 *    readFromNBT) and tells the watching clients every second (getUpdatePacket, world.notifyBlockUpdate); the
 *    client counts its spin for the renderer.
 *  - Its TileEntitySpecialRenderer draws a spinning copper-coloured frame above the block with the charge written
 *    over it, through the Tessellator and the FontRenderer.
 *
 * The Lua sample (docs/examples/mods/coppercraft) has the same beacon through sc.tiles and sc.render. */
package com.example.coppercraft;

import net.minecraft.block.Block;
import net.minecraft.block.SoundType;
import net.minecraft.block.material.Material;
import net.minecraft.block.state.IBlockState;
import net.minecraft.client.renderer.BufferBuilder;
import net.minecraft.client.renderer.GlStateManager;
import net.minecraft.client.renderer.Tessellator;
import net.minecraft.client.renderer.tileentity.TileEntitySpecialRenderer;
import net.minecraft.client.renderer.vertex.DefaultVertexFormats;
import net.minecraft.nbt.NBTTagCompound;
import net.minecraft.network.NetworkManager;
import net.minecraft.network.play.server.SPacketUpdateTileEntity;
import net.minecraft.tileentity.TileEntity;
import net.minecraft.util.ITickable;
import net.minecraft.util.ResourceLocation;
import net.minecraft.world.World;

public final class CopperBeacon {
    private CopperBeacon() {}

    public static final Block BLOCK = new BlockCopperBeacon();

    static final class BlockCopperBeacon extends Block {
        BlockCopperBeacon() {
            super(Material.IRON);
            this.setHardness(2.0F);
            this.setSoundType(SoundType.METAL);
            this.setTranslationKey(Coppercraft.MODID + ".copper_beacon");
            this.setCreativeTab(ModItems.TAB);
            this.setRegistryName(new ResourceLocation(Coppercraft.MODID, "copper_beacon"));
        }

        @Override
        public boolean hasTileEntity(IBlockState state) { return true; }

        @Override
        public TileEntity createTileEntity(World world, IBlockState state) { return new Tile(); }
    }

    public static class Tile extends TileEntity implements ITickable {
        public int charge;
        public float spin, prevSpin;

        @Override
        public void update() {
            if (world.isRemote) {
                prevSpin = spin;
                spin += 4.0F + charge % 20 * 0.1F;
                return;
            }
            charge++;
            if (charge % 20 == 0) {
                markDirty();
                IBlockState s = world.getBlockState(pos);
                world.notifyBlockUpdate(pos, s, s, 3);
            }
        }

        @Override
        public NBTTagCompound writeToNBT(NBTTagCompound compound) {
            super.writeToNBT(compound);
            compound.setInteger("Charge", charge);
            return compound;
        }

        @Override
        public void readFromNBT(NBTTagCompound compound) {
            super.readFromNBT(compound);
            charge = compound.getInteger("Charge");
        }

        @Override
        public NBTTagCompound getUpdateTag() { return writeToNBT(new NBTTagCompound()); }

        @Override
        public SPacketUpdateTileEntity getUpdatePacket() { return new SPacketUpdateTileEntity(pos, 0, getUpdateTag()); }

        @Override
        public void onDataPacket(NetworkManager net, SPacketUpdateTileEntity pkt) { readFromNBT(pkt.getNbtCompound()); }
    }

    /** a spinning square frame above the block, and the charge over it */
    public static class Renderer extends TileEntitySpecialRenderer<Tile> {
        @Override
        public void render(Tile te, double x, double y, double z, float partialTicks, int destroyStage, float alpha) {
            float angle = te.prevSpin + (te.spin - te.prevSpin) * partialTicks;
            GlStateManager.pushMatrix();
            GlStateManager.translate(x + 0.5, y + 1.6, z + 0.5);
            GlStateManager.rotate(angle, 0.0F, 1.0F, 0.0F);
            GlStateManager.disableTexture2D();
            GlStateManager.disableLighting();
            GlStateManager.glLineWidth(3.0F);
            Tessellator tess = Tessellator.getInstance();
            BufferBuilder buf = tess.getBuffer();
            buf.begin(2, DefaultVertexFormats.POSITION_COLOR);   // GL_LINE_LOOP
            buf.pos(-0.4, 0, -0.4).color(0.72F, 0.45F, 0.20F, 1.0F).endVertex();
            buf.pos(0.4, 0, -0.4).color(0.72F, 0.45F, 0.20F, 1.0F).endVertex();
            buf.pos(0.4, 0, 0.4).color(0.30F, 0.60F, 0.44F, 1.0F).endVertex();
            buf.pos(-0.4, 0, 0.4).color(0.30F, 0.60F, 0.44F, 1.0F).endVertex();
            tess.draw();
            GlStateManager.enableTexture2D();
            GlStateManager.popMatrix();
            // the charge, facing the camera's yaw like a sign
            GlStateManager.pushMatrix();
            GlStateManager.translate(x + 0.5, y + 2.1, z + 0.5);
            GlStateManager.rotate(-rendererDispatcher.entityYaw, 0.0F, 1.0F, 0.0F);
            GlStateManager.scale(-0.025F, -0.025F, 0.025F);
            String s = "charge " + te.charge;
            getFontRenderer().drawString(s, -getFontRenderer().getStringWidth(s) / 2, 0, 0xFFB87333);
            GlStateManager.popMatrix();
        }
    }
}

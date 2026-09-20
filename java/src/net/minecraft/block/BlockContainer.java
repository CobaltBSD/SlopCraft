/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.block;

import net.minecraft.block.material.MapColor;
import net.minecraft.block.material.Material;
import net.minecraft.block.state.IBlockState;
import net.minecraft.entity.player.EntityPlayer;
import net.minecraft.item.ItemStack;
import net.minecraft.tileentity.TileEntity;
import net.minecraft.util.EnumBlockRenderType;
import net.minecraft.util.EnumFacing;
import net.minecraft.util.math.BlockPos;
import net.minecraft.world.IWorldNameable;
import net.minecraft.world.World;

public abstract class BlockContainer extends Block implements ITileEntityProvider {
    protected BlockContainer(Material m) { this(m, m.getMaterialMapColor()); }
    protected BlockContainer(Material m, MapColor c) { super(m, c); hasTileEntity = true; }
    protected boolean isInvalidNeighbor(World w, BlockPos pos, EnumFacing f) { return w.getBlockState(pos.offset(f)).getMaterial() == net.minecraft.block.material.Material.CACTUS; }
    protected boolean hasInvalidNeighbor(World w, BlockPos pos) {
        return isInvalidNeighbor(w, pos, EnumFacing.NORTH) || isInvalidNeighbor(w, pos, EnumFacing.SOUTH) || isInvalidNeighbor(w, pos, EnumFacing.WEST) || isInvalidNeighbor(w, pos, EnumFacing.EAST);
    }
    public EnumBlockRenderType getRenderType(IBlockState s) { return EnumBlockRenderType.INVISIBLE; }
    public void breakBlock(World w, BlockPos pos, IBlockState s) { super.breakBlock(w, pos, s); w.removeTileEntity(pos); }
    public void harvestBlock(World w, EntityPlayer p, BlockPos pos, IBlockState s, TileEntity te, ItemStack tool) {
        if (te instanceof IWorldNameable && ((IWorldNameable) te).hasCustomName()) {
            p.addStat(net.minecraft.stats.StatList.getBlockStats(this));
            p.addExhaustion(0.005F);
            if (w.isRemote) return;
            int fortune = net.minecraft.enchantment.EnchantmentHelper.getEnchantmentLevel(net.minecraft.init.Enchantments.FORTUNE, tool);
            net.minecraft.item.Item item = getItemDropped(s, w.rand, fortune);
            if (item == net.minecraft.init.Items.AIR) return;
            ItemStack st = new ItemStack(item, quantityDropped(w.rand));
            st.setStackDisplayName(((IWorldNameable) te).getName());
            spawnAsEntity(w, pos, st);
        } else {
            super.harvestBlock(w, p, pos, s, null, tool);
        }
    }
    public boolean eventReceived(IBlockState s, World w, BlockPos pos, int id, int param) {
        super.eventReceived(s, w, pos, id, param);
        TileEntity te = w.getTileEntity(pos);
        return te != null && te.receiveClientEvent(id, param);
    }
}

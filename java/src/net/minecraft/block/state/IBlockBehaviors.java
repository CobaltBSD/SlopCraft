/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.block.state;

import net.minecraft.block.Block;
import net.minecraft.util.math.BlockPos;
import net.minecraft.world.World;

public interface IBlockBehaviors {
    boolean onBlockEventReceived(World world, BlockPos pos, int id, int param);
    void neighborChanged(World world, BlockPos pos, Block block, BlockPos fromPos);
}

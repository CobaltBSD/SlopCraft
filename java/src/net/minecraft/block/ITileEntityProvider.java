/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.block;

import javax.annotation.Nullable;
import net.minecraft.tileentity.TileEntity;
import net.minecraft.world.World;

public interface ITileEntityProvider {
    @Nullable TileEntity createNewTileEntity(World w, int meta);
}

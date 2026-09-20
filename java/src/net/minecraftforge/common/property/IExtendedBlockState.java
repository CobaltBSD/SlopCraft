/* Forge 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraftforge.common.property;

import com.google.common.collect.ImmutableMap;
import net.minecraft.block.state.IBlockState;

public interface IExtendedBlockState extends IBlockState {
    java.util.Collection<IUnlistedProperty<?>> getUnlistedNames();
    <V> V getValue(IUnlistedProperty<V> property);
    <V> IExtendedBlockState withProperty(IUnlistedProperty<V> property, V value);
    ImmutableMap<IUnlistedProperty<?>, java.util.Optional<?>> getUnlistedProperties();
    IBlockState getClean();
}

/* Forge 1.12.2 API, written from scratch for SlopCraft: unlisted properties are accepted but only carried on the
 * states returned by getExtendedState (the engine bakes JSON models, which do not read them). */
package net.minecraftforge.common.property;

import com.google.common.collect.ImmutableMap;
import net.minecraft.block.Block;
import net.minecraft.block.properties.IProperty;
import net.minecraft.block.state.BlockStateContainer;

public class ExtendedBlockState extends BlockStateContainer {
    private final IUnlistedProperty<?>[] unlisted;
    public ExtendedBlockState(Block block, IProperty<?>[] properties, IUnlistedProperty<?>[] unlisted) { super(block, properties, ImmutableMap.of()); this.unlisted = unlisted; }
    public java.util.Collection<IUnlistedProperty<?>> getUnlistedProperties() { return java.util.Arrays.asList(unlisted); }
}

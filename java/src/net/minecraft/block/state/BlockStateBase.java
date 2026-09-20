/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.block.state;

import java.util.*;
import net.minecraft.block.properties.IProperty;

public abstract class BlockStateBase implements IBlockState {
    public <T extends Comparable<T>> IBlockState cycleProperty(IProperty<T> property) {
        List<T> values = new ArrayList<>(property.getAllowedValues());
        int i = values.indexOf(getValue(property));
        return withProperty(property, values.get((i + 1) % values.size()));
    }
    public String toString() {
        StringBuilder b = new StringBuilder(String.valueOf(net.minecraft.block.Block.REGISTRY.getNameForObject(getBlock())));
        if (!getProperties().isEmpty()) {
            b.append('[');
            boolean first = true;
            for (Map.Entry<IProperty<?>, Comparable<?>> e : getProperties().entrySet()) {
                if (!first) b.append(',');
                first = false;
                b.append(e.getKey().getName()).append('=').append(slopcraft.forge.SCBlockState.valueName(this, e.getKey()));
            }
            b.append(']');
        }
        return b.toString();
    }
}

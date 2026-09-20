/* Minecraft 1.12.2 API, written from scratch for SlopCraft. The states are slopcraft.forge.SCBlockState objects,
 * enumerated over the properties sorted by name with the last one varying fastest (the engine's order too). */
package net.minecraft.block.state;

import java.util.*;
import com.google.common.collect.ImmutableList;
import com.google.common.collect.ImmutableMap;
import com.google.common.collect.ImmutableSortedMap;
import net.minecraft.block.Block;
import net.minecraft.block.properties.IProperty;
import net.minecraftforge.common.property.IUnlistedProperty;
import slopcraft.forge.SCBlockState;

public class BlockStateContainer {
    private final Block block;
    private final ImmutableSortedMap<String, IProperty<?>> properties;
    private final ImmutableList<IBlockState> validStates;
    public final IProperty<?>[] sc_props;
    public final int[] sc_strides;

    public BlockStateContainer(Block block, IProperty<?>... props) { this(block, props, ImmutableMap.of()); }

    protected BlockStateContainer(Block block, IProperty<?>[] props, ImmutableMap<IUnlistedProperty<?>, java.util.Optional<?>> unlisted) {
        this.block = block;
        TreeMap<String, IProperty<?>> m = new TreeMap<>();
        for (IProperty<?> p : props) {
            validateProperty(block, p);
            m.put(p.getName(), p);
        }
        properties = ImmutableSortedMap.copyOf(m);
        sc_props = m.values().toArray(new IProperty<?>[0]);
        sc_strides = new int[sc_props.length];
        int total = 1;
        for (int i = sc_props.length - 1; i >= 0; i--) { sc_strides[i] = total; total *= sc_props[i].getAllowedValues().size(); }
        List<IBlockState> states = new ArrayList<>(total);
        for (int i = 0; i < total; i++) states.add(createState(block, i, unlisted));
        validStates = ImmutableList.copyOf(states);
        for (IBlockState s : validStates) ((SCBlockState) s).sc_link(validStates);
    }

    protected StateImplementation createState(Block block, int index, ImmutableMap<IUnlistedProperty<?>, java.util.Optional<?>> unlisted) {
        return new StateImplementation(block, this, index);
    }

    public static <T extends Comparable<T>> String validateProperty(Block block, IProperty<T> p) {
        String name = p.getName();
        if (!name.matches("^[a-z0-9_]+$")) throw new IllegalArgumentException("Block: " + block.getClass() + " has invalidly named property: " + name);
        for (T v : p.getAllowedValues()) {
            String vn = p.getName(v);
            if (!vn.matches("^[a-z0-9_]+$")) throw new IllegalArgumentException("Block: " + block.getClass() + " has property: " + name + " with invalidly named value: " + vn);
        }
        return name;
    }
    public ImmutableList<IBlockState> getValidStates() { return validStates; }
    public IBlockState getBaseState() { return validStates.get(0); }
    public Block getBlock() { return block; }
    public Collection<IProperty<?>> getProperties() { return properties.values(); }
    public String toString() { return "BlockStateContainer{block=" + Block.REGISTRY.getNameForObject(block) + ", properties=" + properties.keySet() + "}"; }
    public IProperty<?> getProperty(String name) { return properties.get(name); }

    public static class StateImplementation extends SCBlockState {
        protected StateImplementation(Block block, BlockStateContainer container, int index) { super(block, container, index); }
    }

    public static class Builder {
        private final Block block;
        private final List<IProperty<?>> listed = new ArrayList<>();
        private final List<IUnlistedProperty<?>> unlisted = new ArrayList<>();
        public Builder(Block block) { this.block = block; }
        public Builder add(IProperty<?>... props) { Collections.addAll(listed, props); return this; }
        public Builder add(IUnlistedProperty<?>... props) { Collections.addAll(unlisted, props); return this; }
        public BlockStateContainer build() {
            IProperty<?>[] l = listed.toArray(new IProperty<?>[0]);
            if (unlisted.isEmpty()) return new BlockStateContainer(block, l);
            return new net.minecraftforge.common.property.ExtendedBlockState(block, l, unlisted.toArray(new IUnlistedProperty<?>[0]));
        }
    }
}

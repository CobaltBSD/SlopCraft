/* Forge 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraftforge.registries;

import java.util.Collection;
import java.util.Set;
import net.minecraft.util.ResourceLocation;

public interface IForgeRegistry<V extends IForgeRegistryEntry<V>> extends Iterable<V> {
    Class<V> getRegistrySuperType();
    void register(V value);
    void registerAll(V... values);
    boolean containsKey(ResourceLocation key);
    boolean containsValue(V value);
    V getValue(ResourceLocation key);
    ResourceLocation getKey(V value);
    Set<ResourceLocation> getKeys();
    Collection<V> getValuesCollection();
}

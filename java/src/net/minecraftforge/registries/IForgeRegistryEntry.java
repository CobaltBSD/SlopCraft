/* Forge 1.12.2 API, written from scratch for SlopCraft. Everything a mod registers - blocks, items, biomes,
 * enchantments, potions, sound events, entity entries, recipes - implements this. */
package net.minecraftforge.registries;

import net.minecraft.util.ResourceLocation;

public interface IForgeRegistryEntry<V> {
    V setRegistryName(ResourceLocation name);
    ResourceLocation getRegistryName();
    Class<V> getRegistryType();

    abstract class Impl<T extends IForgeRegistryEntry<T>> implements IForgeRegistryEntry<T> {
        private ResourceLocation registryName;

        @SuppressWarnings("unchecked")
        public final T setRegistryName(ResourceLocation name) {
            if (registryName != null)
                throw new IllegalStateException("attempted to set registry name of " + this + " to " + name
                        + " when it already is " + registryName);
            registryName = name;
            return (T) this;
        }

        public final T setRegistryName(String name) { return setRegistryName(new ResourceLocation(name)); }
        public final T setRegistryName(String modid, String name) { return setRegistryName(new ResourceLocation(modid, name)); }
        public final ResourceLocation getRegistryName() { return registryName; }

        @SuppressWarnings("unchecked")
        public Class<T> getRegistryType() { return (Class<T>) getClass(); }
    }
}

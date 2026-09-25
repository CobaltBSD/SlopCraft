/* Forge 1.12.2 API, written from scratch for SlopCraft. Everything a mod registers - blocks, items, biomes,
 * enchantments, potions, sound events, entity entries, recipes - implements this. */
package net.minecraftforge.registries;

import net.minecraft.util.ResourceLocation;

public interface IForgeRegistryEntry<V> {
    V setRegistryName(ResourceLocation name);
    V setRegistryName(String name);
    V setRegistryName(String modid, String name);
    ResourceLocation getRegistryName();
    Class<V> getRegistryType();

    abstract class Impl<V extends IForgeRegistryEntry<V>> implements IForgeRegistryEntry<V> {
        private ResourceLocation registryName;

        @SuppressWarnings("unchecked")
        public final V setRegistryName(ResourceLocation name) {
            if (registryName != null)
                throw new IllegalStateException("attempted to set registry name of " + this + " to " + name
                        + " when it already is " + registryName);
            registryName = name;
            return (V) this;
        }

        public final V setRegistryName(String name) { return setRegistryName(new ResourceLocation(name)); }
        public final V setRegistryName(String modid, String name) { return setRegistryName(new ResourceLocation(modid, name)); }
        public final ResourceLocation getRegistryName() { return registryName; }

        @SuppressWarnings("unchecked")
        public Class<V> getRegistryType() { return (Class<V>) getClass(); }
    }
}

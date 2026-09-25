/* Forge 1.12.2 API, written from scratch for SlopCraft - NOT IMPLEMENTED.
 *
 * Forge keeps one IForgeRegistry per registry super type (Block, Item, Biome, Potion, Enchantment, SoundEvent,
 * EntityEntry, IRecipe, VillagerProfession) and hands mods theirs during RegistryEvent.Register. SlopCraft's
 * registries are C arrays in src/block.c, src/item.c and friends, and nothing bridges them, so registryFor always
 * returns null: a mod's registrations are dropped and @ObjectHolder fields stay null. slopcraft.forge.Registrar is
 * where the bridge would live. */
package net.minecraftforge.registries;

public class RegistryManager {
    public static final RegistryManager ACTIVE = new RegistryManager();
    private RegistryManager() {}

    /** The registry that holds entries of this type, or null when there is none. Always null for now. */
    public static IForgeRegistry<?> registryFor(Class<?> type) { return null; }

    public <V extends IForgeRegistryEntry<V>> IForgeRegistry<V> getRegistry(Class<V> type) { return null; }
}

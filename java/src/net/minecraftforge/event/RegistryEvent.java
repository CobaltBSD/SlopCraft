/* Forge 1.12.2 API, written from scratch for SlopCraft. The events mods register their content from; posted by
 * slopcraft.forge.Registrar between pre-initialisation and initialisation. */
package net.minecraftforge.event;

import net.minecraft.util.ResourceLocation;
import net.minecraftforge.registries.IForgeRegistry;
import net.minecraftforge.registries.IForgeRegistryEntry;
import net.minecraftforge.fml.common.eventhandler.GenericEvent;

public class RegistryEvent<T extends IForgeRegistryEntry<T>> extends GenericEvent<T> {
    RegistryEvent(Class<T> type) { super(type); }

    /** Posted once before the Register events, for mods that create a registry of their own. */
    public static class NewRegistry extends net.minecraftforge.fml.common.eventhandler.Event {}

    /** Posted once per registry: the mod calls getRegistry().register(...) or .registerAll(...). */
    public static class Register<T extends IForgeRegistryEntry<T>> extends RegistryEvent<T> {
        private final IForgeRegistry<T> registry;
        private final ResourceLocation name;

        public Register(ResourceLocation name, IForgeRegistry<T> registry) {
            super(registry == null ? null : registry.getRegistrySuperType());
            this.name = name;
            this.registry = registry;
        }

        public IForgeRegistry<T> getRegistry() { return registry; }
        public ResourceLocation getName() { return name; }
    }
}

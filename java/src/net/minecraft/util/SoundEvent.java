/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.util;

public class SoundEvent extends net.minecraftforge.registries.IForgeRegistryEntry.Impl<SoundEvent> {
    private final ResourceLocation soundName;
    public SoundEvent(ResourceLocation name) { soundName = name; }
    public ResourceLocation getSoundName() { return soundName; }
    public static void registerSounds() {}
}

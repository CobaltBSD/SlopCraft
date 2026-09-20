/* Forge 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraftforge.fml.common.event;

public class FMLModIdMappingEvent extends FMLEvent {
    public final boolean isFrozen;
    public FMLModIdMappingEvent(boolean frozen) { isFrozen = frozen; }
}

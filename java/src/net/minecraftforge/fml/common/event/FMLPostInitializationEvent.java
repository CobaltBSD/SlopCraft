/* Forge 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraftforge.fml.common.event;

import net.minecraftforge.fml.common.LoaderState;

public class FMLPostInitializationEvent extends FMLStateEvent {
    public FMLPostInitializationEvent(Object... data) {}
    public LoaderState.ModState getModState() { return LoaderState.ModState.POSTINITIALIZED; }
    public Object buildSoftDependProxy(String modId, String className, Object... arguments) { return null; }
}

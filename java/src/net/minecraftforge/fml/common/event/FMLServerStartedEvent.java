/* Forge 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraftforge.fml.common.event;

import net.minecraftforge.fml.common.LoaderState;

public class FMLServerStartedEvent extends FMLStateEvent {
    public FMLServerStartedEvent(Object... data) {}
    public LoaderState.ModState getModState() { return LoaderState.ModState.AVAILABLE; }
}

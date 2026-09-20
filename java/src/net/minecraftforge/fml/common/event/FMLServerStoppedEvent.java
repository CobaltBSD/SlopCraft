/* Forge 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraftforge.fml.common.event;

import net.minecraftforge.fml.common.LoaderState;

public class FMLServerStoppedEvent extends FMLStateEvent {
    public FMLServerStoppedEvent(Object... data) {}
    public LoaderState.ModState getModState() { return LoaderState.ModState.AVAILABLE; }
}

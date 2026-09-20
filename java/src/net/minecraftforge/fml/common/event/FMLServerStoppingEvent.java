/* Forge 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraftforge.fml.common.event;

import net.minecraftforge.fml.common.LoaderState;

public class FMLServerStoppingEvent extends FMLStateEvent {
    public FMLServerStoppingEvent(Object... data) {}
    public LoaderState.ModState getModState() { return LoaderState.ModState.AVAILABLE; }
}

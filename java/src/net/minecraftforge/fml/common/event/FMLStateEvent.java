/* Forge 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraftforge.fml.common.event;

import net.minecraftforge.fml.common.LoaderState;
import net.minecraftforge.fml.relauncher.Side;

public abstract class FMLStateEvent extends FMLEvent {
    public FMLStateEvent(Object... data) {}
    public abstract LoaderState.ModState getModState();
    public Side getSide() { return Side.CLIENT; }
}

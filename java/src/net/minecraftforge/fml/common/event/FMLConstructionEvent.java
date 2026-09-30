/* Forge 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraftforge.fml.common.event;

import net.minecraftforge.fml.common.LoaderState;
import net.minecraftforge.fml.relauncher.Side;

public class FMLConstructionEvent extends FMLStateEvent {
    public FMLConstructionEvent(Object... data) {}
    public net.minecraftforge.fml.common.ModClassLoader getModClassLoader() { return net.minecraftforge.fml.common.Loader.instance().getModClassLoader(); }
    public Side getSide() { return Side.CLIENT; }
    public LoaderState.ModState getModState() { return LoaderState.ModState.CONSTRUCTED; }
}

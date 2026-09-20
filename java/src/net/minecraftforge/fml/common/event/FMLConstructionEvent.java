/* Forge 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraftforge.fml.common.event;

import net.minecraftforge.fml.common.LoaderState;
import net.minecraftforge.fml.relauncher.Side;

public class FMLConstructionEvent extends FMLStateEvent {
    public FMLConstructionEvent(Object... data) {}
    public ClassLoader getModClassLoader() { return slopcraft.forge.ModLoader.classLoader; }
    public Side getSide() { return Side.CLIENT; }
    public LoaderState.ModState getModState() { return LoaderState.ModState.CONSTRUCTED; }
}

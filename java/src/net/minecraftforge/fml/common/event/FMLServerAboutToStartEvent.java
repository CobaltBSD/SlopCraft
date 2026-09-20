/* Forge 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraftforge.fml.common.event;

import net.minecraft.server.MinecraftServer;
import net.minecraftforge.fml.common.LoaderState;

public class FMLServerAboutToStartEvent extends FMLStateEvent {
    private final MinecraftServer server;
    public FMLServerAboutToStartEvent(Object... data) { server = (MinecraftServer) data[0]; }
    public MinecraftServer getServer() { return server; }
    public LoaderState.ModState getModState() { return LoaderState.ModState.AVAILABLE; }
}

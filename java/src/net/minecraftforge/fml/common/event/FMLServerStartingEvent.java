/* Forge 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraftforge.fml.common.event;

import net.minecraft.command.ICommand;
import net.minecraft.server.MinecraftServer;
import net.minecraftforge.fml.common.LoaderState;

public class FMLServerStartingEvent extends FMLStateEvent {
    private final MinecraftServer server;
    public FMLServerStartingEvent(Object... data) { server = (MinecraftServer) data[0]; }
    public MinecraftServer getServer() { return server; }
    public LoaderState.ModState getModState() { return LoaderState.ModState.AVAILABLE; }
    public void registerServerCommand(ICommand command) { slopcraft.forge.CommandBridge.register(command); }
}

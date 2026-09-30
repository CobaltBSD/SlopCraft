/* Forge 1.12.2's FMLServerStartingEvent, for the build against the real libraries: a command a mod registers here
 * is kept by slopcraft.forge.Commands, which the engine's command dispatcher asks for commands it does not know. */
package net.minecraftforge.fml.common.event;

import net.minecraft.command.ICommand;
import net.minecraft.server.MinecraftServer;
import net.minecraftforge.fml.common.LoaderState;

public class FMLServerStartingEvent extends FMLStateEvent {
    private final MinecraftServer server;
    public FMLServerStartingEvent(Object... data) { server = data.length > 0 ? (MinecraftServer) data[0] : null; }
    public MinecraftServer getServer() { return server; }
    public LoaderState.ModState getModState() { return LoaderState.ModState.AVAILABLE; }
    public void registerServerCommand(ICommand command) { slopcraft.forge.Commands.register(command); }
}

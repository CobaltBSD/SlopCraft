/* Forge 1.12.2 API, written from scratch for SlopCraft. SlopCraft runs a client with an integrated server in one
 * thread: getSide() is CLIENT, getEffectiveSide() is SERVER while world logic runs (ticks, block and item callbacks)
 * and CLIENT while rendering / in GUIs. */
package net.minecraftforge.fml.common;

import net.minecraft.server.MinecraftServer;
import net.minecraftforge.common.MinecraftForge;
import net.minecraftforge.fml.common.eventhandler.EventBus;
import net.minecraftforge.fml.relauncher.Side;

public class FMLCommonHandler {
    private static final FMLCommonHandler INSTANCE = new FMLCommonHandler();
    public static FMLCommonHandler instance() { return INSTANCE; }
    public Side getSide() { return Side.CLIENT; }
    public Side getEffectiveSide() { return slopcraft.forge.Host.logicalServer() ? Side.SERVER : Side.CLIENT; }
    public EventBus bus() { return MinecraftForge.EVENT_BUS; }
    public MinecraftServer getMinecraftServerInstance() { return MinecraftServer.sc_instance(); }
    public boolean shouldServerBeKilledQuietly() { return false; }
    public String getModName() { return "fml,forge"; }
    public void exitJava(int code, boolean hardExit) { slopcraft.forge.Host.log(1, "a mod asked to exit Java (" + code + "); ignored"); }
    public void raiseException(Throwable t, String message, boolean stopGame) { slopcraft.forge.Host.log(1, message); slopcraft.forge.Host.logThrowable(t); }
    public boolean isDisplayCloseRequested() { return false; }
    public net.minecraft.world.World getWorldThread(net.minecraft.network.INetHandler net) { return slopcraft.forge.WorldBridge.overworld(); }
    public void firePlayerLoggedIn(net.minecraft.entity.player.EntityPlayer player) { MinecraftForge.EVENT_BUS.post(new net.minecraftforge.fml.common.gameevent.PlayerEvent.PlayerLoggedInEvent(player)); }
    public void firePlayerLoggedOut(net.minecraft.entity.player.EntityPlayer player) { MinecraftForge.EVENT_BUS.post(new net.minecraftforge.fml.common.gameevent.PlayerEvent.PlayerLoggedOutEvent(player)); }
}

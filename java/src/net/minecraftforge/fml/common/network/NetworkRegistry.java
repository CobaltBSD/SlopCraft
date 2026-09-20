/* Forge 1.12.2 API, written from scratch for SlopCraft: channels are delivered in process (single player). */
package net.minecraftforge.fml.common.network;

import java.util.*;
import net.minecraft.entity.player.EntityPlayer;
import net.minecraft.world.World;
import net.minecraftforge.fml.common.Loader;
import net.minecraftforge.fml.common.ModContainer;
import net.minecraftforge.fml.common.network.simpleimpl.SimpleNetworkWrapper;

public enum NetworkRegistry {
    INSTANCE;
    public static final int FML_PROTOCOL = 2;
    private final Map<String, IGuiHandler> guiHandlers = new HashMap<>();
    private final Map<Object, ModContainer> guiOwners = new IdentityHashMap<>();
    private final Set<String> channels = new HashSet<>();

    public static class TargetPoint {
        public final double x, y, z, range;
        public final int dimension;
        public TargetPoint(int dimension, double x, double y, double z, double range) { this.x = x; this.y = y; this.z = z; this.range = range; this.dimension = dimension; }
    }

    public SimpleNetworkWrapper newSimpleChannel(String name) { channels.add(name); return new SimpleNetworkWrapper(name); }
    public java.util.EnumMap<net.minecraftforge.fml.relauncher.Side, Object> newChannel(String name, Object... handlers) { channels.add(name); return new java.util.EnumMap<>(net.minecraftforge.fml.relauncher.Side.class); }
    public FMLEventChannel newEventDrivenChannel(String name) { channels.add(name); return new FMLEventChannel(name); }
    public boolean hasChannel(String name, net.minecraftforge.fml.relauncher.Side side) { return channels.contains(name); }

    public void registerGuiHandler(Object mod, IGuiHandler handler) {
        ModContainer mc = slopcraft.forge.ModLoader.containerFor(mod);
        if (mc == null) mc = Loader.instance().activeModContainer();
        if (mc == null) { slopcraft.forge.Host.log(1, "registerGuiHandler: unknown mod " + mod); return; }
        guiHandlers.put(mc.getModId(), handler);
    }
    public IGuiHandler sc_handler(String modId) { return guiHandlers.get(modId); }
    public Object getRemoteGuiContainer(ModContainer mc, EntityPlayer player, int modGuiId, World world, int x, int y, int z) {
        IGuiHandler h = guiHandlers.get(mc.getModId());
        return h == null ? null : h.getServerGuiElement(modGuiId, player, world, x, y, z);
    }
    public Object getLocalGuiContainer(ModContainer mc, EntityPlayer player, int modGuiId, World world, int x, int y, int z) {
        IGuiHandler h = guiHandlers.get(mc.getModId());
        return h == null ? null : h.getClientGuiElement(modGuiId, player, world, x, y, z);
    }
}

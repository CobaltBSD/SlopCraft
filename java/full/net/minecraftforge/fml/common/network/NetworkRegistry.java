/* net.minecraftforge.fml.common.network.NetworkRegistry, bridged. Forge's own, member for member, except that a
 * channel is also opened in the engine (slopcraft.forge.Net): the engine is the connection, so a channel's packets
 * leave through it and come back in through it - on the wire they are FML's, a custom payload on the channel's
 * name. Everything else in the package - FMLEmbeddedChannel, SimpleNetworkWrapper, FMLEventChannel, the codecs,
 * FMLProxyPacket - is Forge's real code, running on real netty EmbeddedChannels. */
package net.minecraftforge.fml.common.network;

import java.util.Collection;
import java.util.EnumMap;
import java.util.HashMap;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.ConcurrentHashMap;
import java.util.stream.Collectors;

import com.google.common.collect.ImmutableMap;
import io.netty.channel.ChannelHandler;
import io.netty.util.AttributeKey;
import net.minecraft.entity.player.EntityPlayer;
import net.minecraft.entity.player.EntityPlayerMP;
import net.minecraft.inventory.Container;
import net.minecraft.network.INetHandler;
import net.minecraft.world.World;
import net.minecraftforge.fml.common.FMLCommonHandler;
import net.minecraftforge.fml.common.Loader;
import net.minecraftforge.fml.common.ModContainer;
import net.minecraftforge.fml.common.discovery.ASMDataTable;
import net.minecraftforge.fml.common.network.FMLOutboundHandler.OutboundTarget;
import net.minecraftforge.fml.common.network.handshake.NetworkDispatcher;
import net.minecraftforge.fml.common.network.internal.NetworkModHolder;
import net.minecraftforge.fml.common.network.simpleimpl.SimpleNetworkWrapper;
import net.minecraftforge.fml.relauncher.Side;

public enum NetworkRegistry {
    INSTANCE;

    private final EnumMap<Side, Map<String, FMLEmbeddedChannel>> channels = new EnumMap<>(Side.class);
    private final Map<ModContainer, NetworkModHolder> registry = new HashMap<>();
    private final Map<ModContainer, IGuiHandler> serverGuiHandlers = new HashMap<>();
    private final Map<ModContainer, IGuiHandler> clientGuiHandlers = new HashMap<>();

    public static final AttributeKey<String> FML_CHANNEL = AttributeKey.valueOf("fml:channelName");
    public static final AttributeKey<Side> CHANNEL_SOURCE = AttributeKey.valueOf("fml:channelSource");
    public static final AttributeKey<ModContainer> MOD_CONTAINER = AttributeKey.valueOf("fml:modContainer");
    public static final AttributeKey<INetHandler> NET_HANDLER = AttributeKey.valueOf("fml:netHandler");
    public static final AttributeKey<Boolean> FML_MARKER = AttributeKey.valueOf("fml:hasMarker");
    public static final byte FML_PROTOCOL = 2;

    NetworkRegistry() {
        channels.put(Side.CLIENT, new ConcurrentHashMap<>());
        channels.put(Side.SERVER, new ConcurrentHashMap<>());
    }

    public static class TargetPoint {
        public final double x, y, z, range;
        public final int dimension;
        public TargetPoint(int dimension, double x, double y, double z, double range) {
            this.x = x; this.y = y; this.z = z; this.range = range; this.dimension = dimension;
        }
    }

    public EnumMap<Side, FMLEmbeddedChannel> newChannel(String name, ChannelHandler... handlers) {
        if (channels.get(Side.CLIENT).containsKey(name) || channels.get(Side.SERVER).containsKey(name) || name.startsWith("MC|")
            || name.startsWith("\u0001") || name.startsWith("FML"))
            throw new RuntimeException("That channel is already registered");
        return open(null, name, handlers);
    }

    public EnumMap<Side, FMLEmbeddedChannel> newChannel(ModContainer container, String name, ChannelHandler... handlers) {
        if (channels.get(Side.CLIENT).containsKey(name) || channels.get(Side.SERVER).containsKey(name) || name.startsWith("MC|")
            || name.startsWith("\u0001") || (name.startsWith("FML") && !"FML".equals(container.getModId())))
            throw new RuntimeException("That channel is already registered");
        return open(container, name, handlers);
    }

    private EnumMap<Side, FMLEmbeddedChannel> open(ModContainer container, String name, ChannelHandler... handlers) {
        EnumMap<Side, FMLEmbeddedChannel> result = new EnumMap<>(Side.class);
        for (Side side : Side.values()) {
            FMLEmbeddedChannel channel = container == null ? new FMLEmbeddedChannel(name, side, handlers)
                                                           : new FMLEmbeddedChannel(container, name, side, handlers);
            channels.get(side).put(name, channel);
            result.put(side, channel);
        }
        slopcraft.forge.Net.open(name);
        return result;
    }

    public SimpleNetworkWrapper newSimpleChannel(String name) { return new SimpleNetworkWrapper(name); }

    public FMLEventChannel newEventDrivenChannel(String name) {
        try {
            java.lang.reflect.Constructor<FMLEventChannel> c = FMLEventChannel.class.getDeclaredConstructor(String.class);
            c.setAccessible(true);
            return c.newInstance(name);
        } catch (ReflectiveOperationException e) {
            throw new RuntimeException("cannot make the event channel " + name, e);
        }
    }

    public FMLEmbeddedChannel getChannel(String name, Side source) { return channels.get(source).get(name); }

    public boolean hasChannel(String channelName, Side source) { return channels.get(source).containsKey(channelName); }

    public Set<String> channelNamesFor(Side side) { return channels.get(side).keySet(); }

    public void registerGuiHandler(Object mod, IGuiHandler handler) {
        ModContainer mc = FMLCommonHandler.instance().findContainerFor(mod);
        if (mc == null) mc = slopcraft.forge.ModLoader.containerFor(mod);
        if (mc == null) mc = Loader.instance().activeModContainer();
        if (mc == null) {
            slopcraft.forge.Host.log(1, "forge: registerGuiHandler for an unknown mod " + mod);
            return;
        }
        serverGuiHandlers.put(mc, handler);
        clientGuiHandlers.put(mc, handler);
    }

    public IGuiHandler sc_handler(String modId) {
        for (Map.Entry<ModContainer, IGuiHandler> e : serverGuiHandlers.entrySet())
            if (e.getKey().getModId().equals(modId)) return e.getValue();
        return null;
    }

    public Container getRemoteGuiContainer(ModContainer mc, EntityPlayerMP player, int modGuiId, World world, int x, int y, int z) {
        IGuiHandler handler = serverGuiHandlers.get(mc);
        return handler != null ? (Container) handler.getServerGuiElement(modGuiId, player, world, x, y, z) : null;
    }

    /** slopcraft.forge.Guis: the server half for any player view */
    public Object getRemoteGuiContainer(ModContainer mc, EntityPlayer player, int modGuiId, World world, int x, int y, int z) {
        IGuiHandler handler = serverGuiHandlers.get(mc);
        return handler != null ? handler.getServerGuiElement(modGuiId, player, world, x, y, z) : null;
    }

    public Object getLocalGuiContainer(ModContainer mc, EntityPlayer player, int modGuiId, World world, int x, int y, int z) {
        IGuiHandler handler = clientGuiHandlers.get(mc);
        return handler != null ? handler.getClientGuiElement(modGuiId, player, world, x, y, z) : null;
    }

    /** Forge's: the mod's NetworkModHolder (slopcraft.forge.ModLoader, as FMLModContainer.constructMod makes it), and
     *  whether it would take a vanilla client and server (testVanillaAcceptance) [fgmisc] */
    public void register(ModContainer fmlModContainer, Class<?> clazz, String remoteVersionRange, ASMDataTable asmHarvestedData) {
        NetworkModHolder holder = new NetworkModHolder(fmlModContainer, clazz, remoteVersionRange, asmHarvestedData);
        registry.put(fmlModContainer, holder);
        holder.testVanillaAcceptance();
    }

    /** Forge's: every network mod accepts a vanilla peer on that side (FMLCommonHandler.handleServerHandshake refuses
     *  a client without FML's marker otherwise) [fgmisc] */
    public boolean isVanillaAccepted(Side from) {
        return registry.values().stream().allMatch(mod -> mod.acceptsVanilla(from));
    }

    public Collection<String> getRequiredMods(Side from) {
        return registry.values().stream().filter(mod -> !mod.acceptsVanilla(from)).map(mod -> mod.getContainer().getName())
                       .sorted().collect(Collectors.toList());
    }

    public Map<ModContainer, NetworkModHolder> registry() { return ImmutableMap.copyOf(registry); }

    public void fireNetworkHandshake(NetworkDispatcher networkDispatcher, Side origin) {
        NetworkHandshakeEstablished handshake = new NetworkHandshakeEstablished(networkDispatcher, networkDispatcher.getNetHandler(), origin);
        for (FMLEmbeddedChannel channel : channels.get(origin).values()) {
            channel.attr(FMLOutboundHandler.FML_MESSAGETARGET).set(OutboundTarget.DISPATCHER);
            channel.attr(FMLOutboundHandler.FML_MESSAGETARGETARGS).set(networkDispatcher);
            channel.pipeline().fireUserEventTriggered(handshake);
        }
    }

    public void cleanAttributes() {
        for (Map<String, FMLEmbeddedChannel> m : channels.values())
            for (FMLEmbeddedChannel c : m.values()) c.cleanAttributes();
    }
}

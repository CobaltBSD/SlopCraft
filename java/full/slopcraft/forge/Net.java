/* Net - a Forge mod's network channels, carried by the engine (src/mods_net.c, src/forge/forge_ext.c).
 *
 * Forge's channel machinery runs as it is: NetworkRegistry makes an FMLEmbeddedChannel per side, a mod's codecs
 * and handlers sit in its pipeline, and FMLOutboundHandler at the end is where a finished FMLProxyPacket leaves.
 * Here is where it leaves to - a custom payload on the channel's name, sent by the engine to the server or to the
 * players a target selects - and where one comes back in: receive() makes the FMLProxyPacket FML's NetworkDispatcher
 * would have made, with the connection's INetHandler (NetHandlerPlayServer for the sending player on the server,
 * NetHandlerPlayClient on the client), and hands it to the channel exactly as FMLProxyPacket.processPacket does.
 *
 * The connection objects a mod reaches - EntityPlayerMP.connection, its NetworkManager, Minecraft.getConnection() -
 * are views made here, one per player, and a packet a mod sends through them goes the same way. */
package slopcraft.forge;

import java.lang.reflect.Field;
import java.util.HashSet;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.ConcurrentHashMap;

import io.netty.buffer.ByteBuf;
import io.netty.buffer.Unpooled;
import net.minecraft.client.Minecraft;
import net.minecraft.client.network.NetHandlerPlayClient;
import net.minecraft.entity.player.EntityPlayer;
import net.minecraft.entity.player.EntityPlayerMP;
import net.minecraft.network.EnumPacketDirection;
import net.minecraft.network.INetHandler;
import net.minecraft.network.NetHandlerPlayServer;
import net.minecraft.network.NetworkManager;
import net.minecraft.network.Packet;
import net.minecraft.network.PacketBuffer;
import net.minecraft.network.play.client.CPacketCustomPayload;
import net.minecraft.network.play.server.SPacketCustomPayload;
import net.minecraft.world.World;
import net.minecraftforge.fml.common.network.FMLEmbeddedChannel;
import net.minecraftforge.fml.common.network.NetworkRegistry;
import net.minecraftforge.fml.common.network.handshake.NetworkDispatcher;
import net.minecraftforge.fml.common.network.internal.FMLProxyPacket;
import net.minecraftforge.fml.relauncher.Side;

public final class Net {
    private Net() {}

    /* mods.h MOD_NET_* */
    public static final int ALL = 0, PLAYER = 1, DIMENSION = 2, AROUND = 3, TRACKING_POINT = 4, TRACKING_ENTITY = 5;

    static native boolean nOpen(String channel);
    static native boolean nToServer(String channel, byte[] data);
    static native int nSend(String channel, int kind, int player, int dim, double x, double y, double z, double range, int entity, byte[] data);
    static native int[] nPlayers(int kind, int player, int dim, double x, double y, double z, double range, int entity);

    /** set by the engine when it registers the natives above; without it (the loader-only tests) nothing is sent */
    static volatile boolean wired;

    public static void open(String channel) {
        if (wired) nOpen(channel);
    }

    public static boolean toServer(String channel, byte[] data) { return wired && nToServer(channel, data); }

    public static int send(String channel, int kind, int player, int dim, double x, double y, double z, double range, int entity, byte[] data) {
        return wired ? nSend(channel, kind, player, dim, x, y, z, range, entity, data) : 0;
    }

    /** the players a server-side target selects: entity id and dimension, pairwise */
    public static int[] players(int kind, int player, int dim, double x, double y, double z, double range, int entity) {
        return wired ? nPlayers(kind, player, dim, x, y, z, range, entity) : new int[0];
    }

    /** a buffer's readable bytes, leaving the buffer as it was */
    public static byte[] bytes(ByteBuf b) {
        byte[] d = new byte[b.readableBytes()];
        b.getBytes(b.readerIndex(), d);
        return d;
    }

    /* ------------------------------------------------------------------ engine -> Java */

    /** A custom payload arrived on a channel a Forge mod opened: on the server from player eid (in dim), on the
     *  client from the server. */
    static void receive(String channel, boolean toServer, int eid, int dim, byte[] data) {
        if (Entities.CHANNEL.equals(channel)) { Entities.receive(toServer, eid, dim, data); return; }
        Side side = toServer ? Side.SERVER : Side.CLIENT;
        FMLEmbeddedChannel ch = NetworkRegistry.INSTANCE.getChannel(channel, side);
        if (ch == null) return;
        FMLProxyPacket pkt = new FMLProxyPacket(new PacketBuffer(Unpooled.wrappedBuffer(data)), channel);
        pkt.setTarget(side);
        INetHandler handler;
        if (toServer) {
            EntityPlayer p = Peers.player(Peers.world(dim, false), eid);
            if (!(p instanceof EntityPlayerMP)) return;
            NetHandlerPlayServer h = serverHandler((EntityPlayerMP) p);
            pkt.setDispatcher(NetworkDispatcher.sc_forPlayer(eid, dim));
            handler = h;
        } else {
            pkt.setDispatcher(NetworkDispatcher.sc_client());
            handler = clientHandler();
            Events.syncClient();
        }
        // the side the packet is handled on is the logical side too (getEffectiveSide), which is what a mod's
        // handler asks to know which player to use
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(toServer);
        try {
            pkt.processPacket(handler);
        } catch (Throwable t) {
            Host.log(1, "forge: channel " + channel + " failed on a packet: " + t);
            Host.logThrowable(t);
        } finally {
            Host.setLogicalServer(saved);
        }
        if (!toServer) Guis.flushPending();
    }

    /* ------------------------------------------------------------------ the connection views */

    private static final Map<Integer, NetHandlerPlayServer> SERVER_HANDLERS = new ConcurrentHashMap<>();
    private static NetHandlerPlayClient client;

    /** EntityPlayerMP.connection for a player view: one NetHandlerPlayServer per engine player */
    public static synchronized NetHandlerPlayServer serverHandler(EntityPlayerMP p) {
        NetHandlerPlayServer h = SERVER_HANDLERS.get(p.sc_id);
        if (h == null || h.player != p) {
            NetworkManager nm = h != null ? h.netManager : new NetworkManager(EnumPacketDirection.SERVERBOUND);
            nm.sc_player = p.sc_id;
            h = new NetHandlerPlayServer(Peers.server(), nm, p);
            SERVER_HANDLERS.put(p.sc_id, h);
            nm.channel().attr(NetworkDispatcher.FML_DISPATCHER).set(NetworkDispatcher.sc_forPlayer(p.sc_id, p.world.sc_dim));
        }
        p.connection = h;
        return h;
    }

    /** Minecraft.getConnection(): the client's one connection */
    public static synchronized NetHandlerPlayClient clientHandler() {
        if (client == null) {
            NetworkManager nm = new NetworkManager(EnumPacketDirection.CLIENTBOUND);
            client = new NetHandlerPlayClient(Minecraft.getMinecraft(), null, nm, null);
            nm.channel().attr(NetworkDispatcher.FML_DISPATCHER).set(NetworkDispatcher.sc_client());
        }
        return client;
    }

    /** a player view was made: give it its connection, as the login does in vanilla */
    static void attach(EntityPlayer p) {
        if (p instanceof EntityPlayerMP) {
            serverHandler((EntityPlayerMP) p);
            // EntityPlayerMP.server, which vanilla's own player code asks (a view is made without a constructor)
            if (((EntityPlayerMP) p).server == null) {
                for (Field f : EntityPlayerMP.class.getDeclaredFields()) {
                    if (f.getType() != net.minecraft.server.MinecraftServer.class) continue;
                    try { Reflect.setField(f, p, Peers.server()); } catch (IllegalAccessException e) { Host.log(1, "forge: " + e); }
                }
            }
        } else if (p instanceof net.minecraft.client.entity.EntityPlayerSP) {
            for (Field f : net.minecraft.client.entity.EntityPlayerSP.class.getDeclaredFields()) {
                if (f.getType() != NetHandlerPlayClient.class) continue;
                try { Reflect.setField(f, p, clientHandler()); } catch (IllegalAccessException e) { Host.log(1, "forge: " + e); }
            }
        }
    }

    public static void forgetPlayer(int eid) { SERVER_HANDLERS.remove(eid); }

    /* ------------------------------------------------------------------ Java -> engine: NetworkManager.sendPacket */

    private static final Set<String> UNSENT = new HashSet<>();

    /** A mod handed a connection a packet. Custom payloads (FMLProxyPacket, SPacketCustomPayload,
     *  CPacketCustomPayload) go out on their channel; the rest are the engine's own business, and are reported. */
    public static void sendPacket(NetworkManager nm, Packet<?> p) {
        boolean server = nm.sc_player >= 0;
        String channel;
        byte[] data;
        if (p instanceof FMLProxyPacket) {
            channel = ((FMLProxyPacket) p).channel();
            data = bytes(((FMLProxyPacket) p).payload());
        } else if (p instanceof SPacketCustomPayload) {
            channel = ((SPacketCustomPayload) p).getChannelName();
            data = bytes(((SPacketCustomPayload) p).getBufferData());
        } else if (p instanceof CPacketCustomPayload) {
            channel = ((CPacketCustomPayload) p).getChannelName();
            data = bytes(((CPacketCustomPayload) p).getBufferData());
        } else {
            if (Packets.send(nm.sc_player, p)) return;
            synchronized (UNSENT) {
                if (UNSENT.add(p.getClass().getName()))
                    Host.log(1, "forge: a mod sent " + p.getClass().getSimpleName() + " itself; the engine sends its own, so this one is dropped");
            }
            return;
        }
        if (server) send(channel, PLAYER, nm.sc_player, 0, 0, 0, 0, 0, 0, data);
        else toServer(channel, data);
    }

    static World worldOf(int dim, boolean remote) { return Peers.world(dim, remote); }
}

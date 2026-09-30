/* net.minecraftforge.fml.common.network.FMLOutboundHandler, bridged: the end of every mod channel's pipeline, where
 * a finished FMLProxyPacket leaves for the connection. Forge's targets, with Forge's argument checks and Forge's
 * errors; the players a server-side target selects are chosen by the engine (mods_net.c), which has the player
 * list, the chunk map and the entity tracker, and the packet goes out through it as a custom payload on the
 * channel's name. DISPATCHER and REPLY go to the NetworkDispatcher named, as in Forge; NOWHERE stays in the
 * EmbeddedChannel's outbound queue (FMLEmbeddedChannel.generatePacketFrom reads it from there). */
package net.minecraftforge.fml.common.network;

import java.util.ArrayList;
import java.util.List;

import com.google.common.collect.ImmutableList;
import com.google.common.collect.ImmutableSet;
import com.google.common.collect.Sets;
import io.netty.channel.ChannelHandlerContext;
import io.netty.channel.ChannelOutboundHandlerAdapter;
import io.netty.channel.ChannelPromise;
import io.netty.util.AttributeKey;
import net.minecraft.entity.Entity;
import net.minecraft.entity.player.EntityPlayerMP;
import net.minecraftforge.fml.common.network.NetworkRegistry.TargetPoint;
import net.minecraftforge.fml.common.network.handshake.NetworkDispatcher;
import net.minecraftforge.fml.common.network.internal.FMLProxyPacket;
import net.minecraftforge.fml.relauncher.Side;
import slopcraft.forge.Net;

public class FMLOutboundHandler extends ChannelOutboundHandlerAdapter {
    public static final AttributeKey<OutboundTarget> FML_MESSAGETARGET = AttributeKey.valueOf("fml:outboundTarget");
    public static final AttributeKey<Object> FML_MESSAGETARGETARGS = AttributeKey.valueOf("fml:outboundTargetArgs");

    public enum OutboundTarget {
        NOWHERE(Sets.immutableEnumSet(Side.CLIENT, Side.SERVER)) {
            @Override public void validateArgs(Object args) {}
            @Override public List<NetworkDispatcher> selectNetworks(Object args, ChannelHandlerContext context, FMLProxyPacket packet) { return null; }
        },
        DISPATCHER(Sets.immutableEnumSet(Side.SERVER)) {
            @Override public void validateArgs(Object args) {
                if (!(args instanceof NetworkDispatcher)) throw new RuntimeException("DISPATCHER expects a NetworkDispatcher");
            }
            @Override public List<NetworkDispatcher> selectNetworks(Object args, ChannelHandlerContext context, FMLProxyPacket packet) {
                return ImmutableList.of((NetworkDispatcher) args);
            }
        },
        REPLY(Sets.immutableEnumSet(Side.SERVER)) {
            @Override public void validateArgs(Object args) {}
            @Override public List<NetworkDispatcher> selectNetworks(Object args, ChannelHandlerContext context, FMLProxyPacket packet) {
                return packet.getDispatcher() == null ? ImmutableList.of() : ImmutableList.of(packet.getDispatcher());
            }
        },
        PLAYER(Sets.immutableEnumSet(Side.SERVER)) {
            @Override public void validateArgs(Object args) {
                if (!(args instanceof EntityPlayerMP)) throw new RuntimeException("PLAYER target expects a Player arg");
            }
            @Override public List<NetworkDispatcher> selectNetworks(Object args, ChannelHandlerContext context, FMLProxyPacket packet) {
                EntityPlayerMP p = (EntityPlayerMP) args;
                return p.sc_bound ? ImmutableList.of(NetworkDispatcher.sc_forPlayer(p.sc_id, p.world.sc_dim)) : ImmutableList.of();
            }
        },
        ALL(Sets.immutableEnumSet(Side.SERVER)) {
            @Override public void validateArgs(Object args) {}
            @Override public List<NetworkDispatcher> selectNetworks(Object args, ChannelHandlerContext context, FMLProxyPacket packet) {
                return dispatchers(Net.players(Net.ALL, 0, 0, 0, 0, 0, 0, 0));
            }
        },
        DIMENSION(Sets.immutableEnumSet(Side.SERVER)) {
            @Override public void validateArgs(Object args) {
                if (!(args instanceof Integer)) throw new RuntimeException("DIMENSION expects an integer argument");
            }
            @Override public List<NetworkDispatcher> selectNetworks(Object args, ChannelHandlerContext context, FMLProxyPacket packet) {
                return dispatchers(Net.players(Net.DIMENSION, 0, (Integer) args, 0, 0, 0, 0, 0));
            }
        },
        ALLAROUNDPOINT(Sets.immutableEnumSet(Side.SERVER)) {
            @Override public void validateArgs(Object args) {
                if (!(args instanceof TargetPoint)) throw new RuntimeException("ALLAROUNDPOINT expects a TargetPoint argument");
            }
            @Override public List<NetworkDispatcher> selectNetworks(Object args, ChannelHandlerContext context, FMLProxyPacket packet) {
                TargetPoint tp = (TargetPoint) args;
                return dispatchers(Net.players(Net.AROUND, 0, tp.dimension, tp.x, tp.y, tp.z, tp.range, 0));
            }
        },
        TRACKING_POINT(Sets.immutableEnumSet(Side.SERVER)) {
            @Override public void validateArgs(Object args) {
                if (!(args instanceof TargetPoint)) throw new RuntimeException("TRACKING_POINT expects a TargetPoint argument");
            }
            @Override public List<NetworkDispatcher> selectNetworks(Object args, ChannelHandlerContext context, FMLProxyPacket packet) {
                TargetPoint tp = (TargetPoint) args;
                return dispatchers(Net.players(Net.TRACKING_POINT, 0, tp.dimension, tp.x, tp.y, tp.z, tp.range, 0));
            }
        },
        TRACKING_ENTITY(Sets.immutableEnumSet(Side.SERVER)) {
            @Override public void validateArgs(Object args) {
                if (!(args instanceof Entity)) throw new RuntimeException("TRACKING_ENTITY expects an Entity argument");
            }
            @Override public List<NetworkDispatcher> selectNetworks(Object args, ChannelHandlerContext context, FMLProxyPacket packet) {
                Entity e = (Entity) args;
                if (!e.sc_bound) return ImmutableList.of();
                return dispatchers(Net.players(Net.TRACKING_ENTITY, 0, e.world.sc_dim, 0, 0, 0, 0, e.sc_id));
            }
        },
        TOSERVER(Sets.immutableEnumSet(Side.CLIENT)) {
            @Override public void validateArgs(Object args) {}
            @Override public List<NetworkDispatcher> selectNetworks(Object args, ChannelHandlerContext context, FMLProxyPacket packet) {
                return ImmutableList.of(NetworkDispatcher.sc_client());
            }
        };

        public final ImmutableSet<Side> allowed;

        OutboundTarget(ImmutableSet<Side> sides) { this.allowed = sides; }

        public abstract void validateArgs(Object args);
        public abstract List<NetworkDispatcher> selectNetworks(Object args, ChannelHandlerContext context, FMLProxyPacket packet);

        /** player entity ids and their dimensions, pairwise, as Net.players answers */
        static List<NetworkDispatcher> dispatchers(int[] ids) {
            List<NetworkDispatcher> out = new ArrayList<>();
            if (ids != null) for (int i = 0; i + 1 < ids.length; i += 2) out.add(NetworkDispatcher.sc_forPlayer(ids[i], ids[i + 1]));
            return out;
        }
    }

    @Override
    public void write(ChannelHandlerContext ctx, Object msg, ChannelPromise promise) throws Exception {
        if (!(msg instanceof FMLProxyPacket)) return;
        FMLProxyPacket pkt = (FMLProxyPacket) msg;
        Object args = null;
        NetworkDispatcher dispatcher = ctx.channel().attr(NetworkDispatcher.FML_DISPATCHER).get();
        if (dispatcher != null) {
            ctx.write(msg, promise);
            return;
        }
        OutboundTarget target = ctx.channel().attr(FML_MESSAGETARGET).get();
        Side channelSide = ctx.channel().attr(NetworkRegistry.CHANNEL_SOURCE).get();
        if (target != null && target.allowed.contains(channelSide)) {
            args = ctx.channel().attr(FML_MESSAGETARGETARGS).get();
            target.validateArgs(args);
        } else if (channelSide == Side.CLIENT) {
            target = OutboundTarget.TOSERVER;
        } else {
            throw new FMLNetworkException("Packet arrived at the outbound handler without a valid target!");
        }
        String channel = pkt.channel();
        switch (target) {
        case NOWHERE:
            ctx.write(msg, promise);
            return;
        case TOSERVER:
            Net.toServer(channel, Net.bytes(pkt.payload()));
            break;
        case ALL:
            Net.send(channel, Net.ALL, 0, 0, 0, 0, 0, 0, 0, Net.bytes(pkt.payload()));
            break;
        case DIMENSION:
            Net.send(channel, Net.DIMENSION, 0, (Integer) args, 0, 0, 0, 0, 0, Net.bytes(pkt.payload()));
            break;
        case ALLAROUNDPOINT:
        case TRACKING_POINT: {
            TargetPoint tp = (TargetPoint) args;
            Net.send(channel, target == OutboundTarget.ALLAROUNDPOINT ? Net.AROUND : Net.TRACKING_POINT, 0, tp.dimension,
                     tp.x, tp.y, tp.z, tp.range, 0, Net.bytes(pkt.payload()));
            break;
        }
        default: {
            List<NetworkDispatcher> dispatchers = target.selectNetworks(args, ctx, pkt);
            if (dispatchers == null) {
                ctx.write(msg, promise);
                return;
            }
            for (NetworkDispatcher d : dispatchers) d.sendProxy(pkt);
        }
        }
        promise.setSuccess();
    }
}

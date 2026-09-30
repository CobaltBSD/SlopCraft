/* Packets - the vanilla packets a Forge mod builds and sends itself (player.connection.sendPacket(...)), turned
 * into what the engine does with them. The engine keeps its own clients up to date, so most of these have nothing
 * to add; the ones that carry a mod's own data do. */
package slopcraft.forge;

import net.minecraft.network.Packet;

public final class Packets {
    private Packets() {}

    /** true when the packet was taken; player is the server's player the connection goes to, -1 for the server.
     *  A clientbound packet of the play protocol goes to that player as it is (a boss's SPacketUpdateBossInfo, a
     *  title, a sound): the engine's client reads vanilla's protocol. */
    static boolean send(int player, Packet<?> p) {
        if (player < 0 || p == null) return false;
        try {
            Integer id = net.minecraft.network.EnumConnectionState.PLAY.getPacketId(net.minecraft.network.EnumPacketDirection.CLIENTBOUND, p);
            if (id == null) return false;
            net.minecraft.network.PacketBuffer b = new net.minecraft.network.PacketBuffer(io.netty.buffer.Unpooled.buffer());
            p.writePacketData(b);
            return SimNative.sendTo(player, id, Net.bytes(b));
        } catch (Throwable t) {
            Host.log(1, "forge: sending " + p.getClass().getName() + ": " + t);
            return false;
        }
    }
}

/* The client half of the copper beacon, and the sample's key binding, network channel and drawing:
 *
 *  - a key binding (K, "Ping the beacons") in the Controls screen, read every client tick (isPressed);
 *  - a SimpleNetworkWrapper channel: the key sends Ping to the server, which counts the beacons around the player
 *    and answers Pong, which the client shows;
 *  - RenderWorldLastEvent: a box drawn around every copper beacon in sight, through walls;
 *  - RenderGameOverlayEvent.Post: a line of text over the HUD with the last answer.
 *
 * The Lua sample (docs/examples/mods/coppercraft) does the same with sc.keys, sc.net.channel and sc.render. */
package com.example.coppercraft;

import io.netty.buffer.ByteBuf;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.BufferBuilder;
import net.minecraft.client.renderer.GlStateManager;
import net.minecraft.client.renderer.Tessellator;
import net.minecraft.client.renderer.vertex.DefaultVertexFormats;
import net.minecraft.client.settings.KeyBinding;
import net.minecraft.entity.Entity;
import net.minecraft.entity.player.EntityPlayerMP;
import net.minecraft.tileentity.TileEntity;
import net.minecraftforge.client.event.RenderGameOverlayEvent;
import net.minecraftforge.client.event.RenderWorldLastEvent;
import net.minecraftforge.fml.client.registry.ClientRegistry;
import net.minecraftforge.fml.common.eventhandler.SubscribeEvent;
import net.minecraftforge.fml.common.gameevent.TickEvent;
import net.minecraftforge.fml.common.network.NetworkRegistry;
import net.minecraftforge.fml.common.network.simpleimpl.IMessage;
import net.minecraftforge.fml.common.network.simpleimpl.IMessageHandler;
import net.minecraftforge.fml.common.network.simpleimpl.MessageContext;
import net.minecraftforge.fml.common.network.simpleimpl.SimpleNetworkWrapper;
import net.minecraftforge.fml.relauncher.Side;

public final class CopperClient {
    private CopperClient() {}

    public static final SimpleNetworkWrapper NET = NetworkRegistry.INSTANCE.newSimpleChannel(Coppercraft.MODID);
    static KeyBinding PING;
    static String lastPong = "press K";

    /** both sides: the channel's messages (common code, as a mod registers them in preInit) */
    static void registerMessages() {
        NET.registerMessage(PingHandler.class, Ping.class, 0, Side.SERVER);
        NET.registerMessage(PongHandler.class, Pong.class, 1, Side.CLIENT);
    }

    /** the client's parts: the key, the renderer, the event handlers */
    static void clientInit() {
        PING = new KeyBinding("key.coppercraft.ping", 37, "key.categories.coppercraft");
        ClientRegistry.registerKeyBinding(PING);
        ClientRegistry.bindTileEntitySpecialRenderer(CopperBeacon.Tile.class, new CopperBeacon.Renderer());
        net.minecraftforge.common.MinecraftForge.EVENT_BUS.register(new CopperClient.Events());
    }

    public static class Ping implements IMessage {
        public Ping() {}
        @Override public void fromBytes(ByteBuf buf) {}
        @Override public void toBytes(ByteBuf buf) {}
    }

    public static class Pong implements IMessage {
        int beacons, charge;
        public Pong() {}
        Pong(int beacons, int charge) { this.beacons = beacons; this.charge = charge; }
        @Override public void fromBytes(ByteBuf buf) { beacons = buf.readInt(); charge = buf.readInt(); }
        @Override public void toBytes(ByteBuf buf) { buf.writeInt(beacons); buf.writeInt(charge); }
    }

    /** the server: count the beacons within 32 blocks of the player who asked, and answer */
    public static class PingHandler implements IMessageHandler<Ping, Pong> {
        @Override
        public Pong onMessage(Ping message, MessageContext ctx) {
            EntityPlayerMP p = ctx.getServerHandler().player;
            int n = 0, charge = 0;
            for (TileEntity te : p.world.loadedTileEntityList) {
                if (!(te instanceof CopperBeacon.Tile) || te.getDistanceSq(p.posX, p.posY, p.posZ) > 32 * 32) continue;
                n++;
                charge += ((CopperBeacon.Tile) te).charge;
            }
            Coppercraft.log.info("coppercraft: ping from {}: {} beacon(s)", p.getName(), n);
            return new Pong(n, charge);
        }
    }

    public static class PongHandler implements IMessageHandler<Pong, IMessage> {
        @Override
        public IMessage onMessage(Pong message, MessageContext ctx) {
            lastPong = message.beacons + " beacon(s), total charge " + message.charge;
            Coppercraft.log.info("coppercraft: pong: {}", lastPong);
            return null;
        }
    }

    public static class Events {
        @SubscribeEvent
        public void tick(TickEvent.ClientTickEvent e) {
            if (e.phase == TickEvent.Phase.END && PING != null && PING.isPressed()) NET.sendToServer(new Ping());
        }

        @SubscribeEvent
        public void world(RenderWorldLastEvent e) {
            Minecraft mc = Minecraft.getMinecraft();
            Entity view = mc.player;
            if (view == null || mc.world == null) return;
            double cx = view.lastTickPosX + (view.posX - view.lastTickPosX) * e.getPartialTicks();
            double cy = view.lastTickPosY + (view.posY - view.lastTickPosY) * e.getPartialTicks();
            double cz = view.lastTickPosZ + (view.posZ - view.lastTickPosZ) * e.getPartialTicks();
            GlStateManager.pushMatrix();
            GlStateManager.translate(-cx, -cy, -cz);
            GlStateManager.disableTexture2D();
            GlStateManager.disableDepth();
            GlStateManager.glLineWidth(2.0F);
            Tessellator tess = Tessellator.getInstance();
            BufferBuilder buf = tess.getBuffer();
            buf.begin(1, DefaultVertexFormats.POSITION_COLOR);   // GL_LINES
            for (TileEntity te : mc.world.loadedTileEntityList) {
                if (!(te instanceof CopperBeacon.Tile)) continue;
                double x = te.getPos().getX() - 0.02, y = te.getPos().getY() - 0.02, z = te.getPos().getZ() - 0.02, s = 1.04;
                double[][] c = {{x, y, z}, {x + s, y, z}, {x + s, y, z + s}, {x, y, z + s}};
                for (int i = 0; i < 4; i++) {
                    double[] a = c[i], b = c[(i + 1) % 4];
                    line(buf, a[0], a[1], a[2], b[0], b[1], b[2]);
                    line(buf, a[0], a[1] + s, a[2], b[0], b[1] + s, b[2]);
                    line(buf, a[0], a[1], a[2], a[0], a[1] + s, a[2]);
                }
            }
            tess.draw();
            GlStateManager.enableDepth();
            GlStateManager.enableTexture2D();
            GlStateManager.popMatrix();
        }

        private static void line(BufferBuilder buf, double x0, double y0, double z0, double x1, double y1, double z1) {
            buf.pos(x0, y0, z0).color(1.0F, 0.6F, 0.2F, 1.0F).endVertex();
            buf.pos(x1, y1, z1).color(1.0F, 0.6F, 0.2F, 1.0F).endVertex();
        }

        @SubscribeEvent
        public void hud(RenderGameOverlayEvent.Post e) {
            if (e.getType() != RenderGameOverlayEvent.ElementType.ALL) return;
            Minecraft.getMinecraft().fontRenderer.drawStringWithShadow("Coppercraft: " + lastPong, 2, 2, 0xFFB87333);
        }
    }
}

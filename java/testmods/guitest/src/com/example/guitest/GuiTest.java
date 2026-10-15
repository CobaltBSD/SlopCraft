/* GuiTest - a Forge mod written against the real API, the acceptance test for the Forge layer's small open items of
 * round 4 (docs/manual ch. 19): what a screen or the HUD draws with the fog, the light map and texture units past 0;
 * vanilla's GuiCrafting shown with no server window (the recipe book); a LoadingScreenRenderer frame presented by
 * Minecraft.updateDisplay; GuiNewChat's line lists and RenderGameOverlayEvent.Chat; the natives LWJGL's library writes
 * by hand (INTEL_map_texture, NV_vertex_array_range's allocator, NVVideoCaptureUtil).
 *
 * It writes config/guitest.txt. What a screenshot shows over the HUD (scaled pixels, at the top):
 *   (10, 40)  30x30  a white quad drawn with the fog on, its colour red and its range 0..1: red
 *   (50, 40)  30x30  a white quad with the light map on and its vertices at no light: dark (as dark as night is)
 *   (90, 40)  30x30  a white quad on unit 0 with the dirt texture bound on unit 1 and enabled: dirt-modulated
 *   (130, 40) 30x30  the same quad with nothing on unit 1: white (the unit's texturing went off again)
 * config/guitest-open.txt names what it does at client tick 100: "crafting" (a GuiCrafting over a workbench made on the
 * client), "loading" (a LoadingScreenRenderer's frame), "chat" (a line with an item link, then its drawn line read).
 * guitest:map (GuiTestMap) is a map whose decoration draws itself with raw GL. */
package com.example.guitest;

import java.io.File;
import java.io.FileWriter;
import java.nio.file.Files;
import java.util.List;

import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.ChatLine;
import net.minecraft.client.gui.GuiNewChat;
import net.minecraft.client.renderer.BufferBuilder;
import net.minecraft.client.renderer.GlStateManager;
import net.minecraft.client.renderer.OpenGlHelper;
import net.minecraft.client.renderer.Tessellator;
import net.minecraft.client.renderer.vertex.DefaultVertexFormats;
import net.minecraft.init.Items;
import net.minecraft.item.ItemStack;
import net.minecraft.util.ResourceLocation;
import net.minecraft.util.text.ITextComponent;
import net.minecraft.util.text.TextComponentString;
import net.minecraft.util.text.event.HoverEvent;
import net.minecraftforge.client.event.RenderGameOverlayEvent;
import net.minecraftforge.common.MinecraftForge;
import net.minecraftforge.fml.common.Mod;
import net.minecraftforge.fml.common.event.FMLPreInitializationEvent;
import net.minecraftforge.fml.common.eventhandler.SubscribeEvent;
import net.minecraftforge.fml.common.gameevent.TickEvent;
import net.minecraftforge.fml.relauncher.ReflectionHelper;

@Mod(modid = GuiTest.MODID, name = "GuiTest", version = "1.0.0", acceptedMinecraftVersions = "[1.12.2]", clientSideOnly = true)
public class GuiTest {
    public static final String MODID = "guitest";

    private static File out;
    private static String open = "";

    static synchronized void log(String line) {
        try (FileWriter w = new FileWriter(out, true)) {
            w.write(line + "\n");
        } catch (Exception e) {
            // nothing to do
        }
    }

    @Mod.EventHandler
    public void preInit(FMLPreInitializationEvent e) {
        File dir = e.getModConfigurationDirectory();
        out = new File(dir, "guitest.txt");
        try { open = new String(Files.readAllBytes(new File(dir, "guitest-open.txt").toPath())).trim(); }
        catch (Exception ex) { open = ""; }
        log("preinit open=" + open);
        MinecraftForge.EVENT_BUS.register(this);
    }

    /** the map item whose decoration draws itself (GuiTestMap) */
    @SubscribeEvent
    public void items(net.minecraftforge.event.RegistryEvent.Register<net.minecraft.item.Item> e) {
        e.getRegistry().register(new GuiTestMap().setRegistryName(MODID, "map"));
    }

    private static void quad(int x, int y, int s, boolean light, int lu, int lv) {
        Tessellator t = Tessellator.getInstance();
        BufferBuilder b = t.getBuffer();
        if (light) {
            b.begin(7, DefaultVertexFormats.BLOCK);   // position, colour, texture, light map
            b.pos(x, y + s, 0).color(255, 255, 255, 255).tex(0, 1).lightmap(lu, lv).endVertex();
            b.pos(x + s, y + s, 0).color(255, 255, 255, 255).tex(1, 1).lightmap(lu, lv).endVertex();
            b.pos(x + s, y, 0).color(255, 255, 255, 255).tex(1, 0).lightmap(lu, lv).endVertex();
            b.pos(x, y, 0).color(255, 255, 255, 255).tex(0, 0).lightmap(lu, lv).endVertex();
        } else {
            b.begin(7, DefaultVertexFormats.POSITION_TEX);
            b.pos(x, y + s, 0).tex(0, 1).endVertex();
            b.pos(x + s, y + s, 0).tex(1, 1).endVertex();
            b.pos(x + s, y, 0).tex(1, 0).endVertex();
            b.pos(x, y, 0).tex(0, 0).endVertex();
        }
        t.draw();
    }

    private static boolean hudLogged;

    @SubscribeEvent
    public void hud(RenderGameOverlayEvent.Post e) {
        if (e.getType() != RenderGameOverlayEvent.ElementType.ALL) return;
        Minecraft mc = Minecraft.getMinecraft();
        GlStateManager.color(1, 1, 1, 1);
        GlStateManager.disableBlend();
        // a white texture: the font's blank cell would do, but a plain white quad needs texturing off on unit 0
        GlStateManager.disableTexture2D();
        // 1. the fog: linear, red, over 0..1 in eye distance - the GUI's quads are 100+ away: all fog colour
        GlStateManager.enableFog();
        GlStateManager.setFog(GlStateManager.FogMode.LINEAR);
        GlStateManager.setFogStart(0.0F);
        GlStateManager.setFogEnd(1.0F);
        java.nio.FloatBuffer red = net.minecraft.client.renderer.GLAllocation.createDirectFloatBuffer(16);
        red.put(1.0F).put(0.0F).put(0.0F).put(1.0F).flip();
        GlStateManager.glFog(2918, red);
        quad(10, 40, 30, false, 0, 0);
        GlStateManager.disableFog();
        // 2. the light map, the vertices at no light
        GlStateManager.enableTexture2D();
        mc.getTextureManager().bindTexture(new ResourceLocation("textures/blocks/quartz_block_top.png"));
        mc.entityRenderer.enableLightmap();
        quad(50, 40, 30, true, 0, 0);
        mc.entityRenderer.disableLightmap();
        // 3. unit 1 textured with dirt, over unit 0's white
        mc.getTextureManager().bindTexture(new ResourceLocation("textures/blocks/quartz_block_top.png"));
        GlStateManager.setActiveTexture(OpenGlHelper.lightmapTexUnit);
        GlStateManager.enableTexture2D();
        mc.getTextureManager().bindTexture(new ResourceLocation("textures/blocks/dirt.png"));
        OpenGlHelper.setLightmapTextureCoords(OpenGlHelper.lightmapTexUnit, 0.5F, 0.5F);
        GlStateManager.setActiveTexture(OpenGlHelper.defaultTexUnit);
        quad(90, 40, 30, false, 0, 0);
        GlStateManager.setActiveTexture(OpenGlHelper.lightmapTexUnit);
        GlStateManager.disableTexture2D();
        GlStateManager.setActiveTexture(OpenGlHelper.defaultTexUnit);
        // 4. nothing on unit 1 now
        quad(130, 40, 30, false, 0, 0);
        if (!hudLogged) { hudLogged = true; log("hud drawn"); }
    }

    /** RenderGameOverlayEvent.Chat: the chat's corner */
    @SubscribeEvent
    public void chatPre(RenderGameOverlayEvent.Chat e) {
        if (chatReport == 1) log("chat event x=" + e.getPosX() + " y=" + e.getPosY());
    }

    private static int chatReport;

    @SubscribeEvent
    public void chatPost(RenderGameOverlayEvent.Post e) {
        if (e.getType() != RenderGameOverlayEvent.ElementType.CHAT || chatReport != 1) return;
        chatReport = 2;
        GuiNewChat chat = Minecraft.getMinecraft().ingameGUI.getChatGUI();
        List<ChatLine> drawn = ReflectionHelper.getPrivateValue(GuiNewChat.class, chat, "drawnChatLines", "field_146253_i");
        List<ChatLine> lines = ReflectionHelper.getPrivateValue(GuiNewChat.class, chat, "chatLines", "field_146252_h");
        int scroll = ReflectionHelper.getPrivateValue(GuiNewChat.class, chat, "scrollPos", "field_146250_j");
        log("chat drawn=" + drawn.size() + " lines=" + lines.size() + " scroll=" + scroll);
        if (!drawn.isEmpty()) {
            ChatLine l = drawn.get(0);
            ITextComponent c = l.getChatComponent();
            log("chat line0 text=" + c.getUnformattedText() + " siblings=" + c.getSiblings().size() + " counter="
                + (Minecraft.getMinecraft().ingameGUI.getUpdateCounter() - l.getUpdatedCounter()));
            for (ITextComponent s : c.getSiblings()) {
                HoverEvent h = s.getStyle().getHoverEvent();
                if (h != null && h.getAction() == HoverEvent.Action.SHOW_ITEM) {
                    try {
                        ItemStack st = new ItemStack(net.minecraft.nbt.JsonToNBT.getTagFromJson(h.getValue().getUnformattedText()));
                        log("chat item " + st.getItem().getRegistryName() + " x" + st.getCount() + " color=" + s.getStyle().getColor());
                    } catch (Exception ex) {
                        log("chat item unreadable " + ex);
                    }
                }
            }
        }
    }

    private static int ticks;

    @SubscribeEvent
    public void tick(TickEvent.ClientTickEvent e) {
        if (e.phase != TickEvent.Phase.END) return;
        Minecraft mc = Minecraft.getMinecraft();
        if (mc.world == null || mc.player == null) return;
        if (++ticks == 60) natives();
        if (ticks != 100) return;
        if (open.contains("crafting")) {
            mc.displayGuiScreen(new net.minecraft.client.gui.inventory.GuiCrafting(mc.player.inventory, mc.world));
            log("crafting shown screen=" + (mc.currentScreen == null ? "none" : mc.currentScreen.getClass().getSimpleName()));
        }
        if (open.contains("loading")) {
            mc.loadingScreen.resetProgressAndMessage("GuiTest is working");
            mc.loadingScreen.displayLoadingString("half way");
            for (int i = 0; i < 3; i++) {
                mc.loadingScreen.setLoadingProgress(50);
                try { Thread.sleep(120); } catch (InterruptedException ignored) { /* no */ }
            }
            log("loading shown");
        }
        if (open.contains("chat")) {
            ItemStack st = new ItemStack(Items.DIAMOND_SWORD);
            ITextComponent link = new TextComponentString("[Diamond Sword]");
            link.getStyle().setColor(net.minecraft.util.text.TextFormatting.AQUA)
                .setHoverEvent(new HoverEvent(HoverEvent.Action.SHOW_ITEM, new TextComponentString(st.writeToNBT(new net.minecraft.nbt.NBTTagCompound()).toString())));
            ITextComponent msg = new TextComponentString("look: ").appendSibling(link).appendSibling(new TextComponentString(" here"));
            mc.ingameGUI.getChatGUI().printChatMessage(msg);
            chatReport = 1;
            log("chat printed");
        }
    }

    private static void natives() {
        org.lwjgl.opengl.ContextCapabilities caps = org.lwjgl.opengl.GLContext.getCapabilities();
        log("natives intel=" + caps.GL_INTEL_map_texture + " nv_range=" + caps.GL_NV_vertex_array_range + " nv_capture=" + caps.GL_NV_video_capture);
        try { org.lwjgl.opengl.INTELMapTexture.glMapTexture2DINTEL(0, 0, 16, 0, java.nio.IntBuffer.allocate(1), java.nio.IntBuffer.allocate(1), null); log("intel map: ran"); }
        catch (Throwable t) { log("intel map: " + t.getClass().getSimpleName() + " " + t.getMessage()); }
        try { java.nio.ByteBuffer b = org.lwjgl.opengl.NVVertexArrayRange.glAllocateMemoryNV(1024, 0, 0, 0.5F); log("nv allocate: " + (b == null ? "null" : b.capacity())); }
        catch (Throwable t) { log("nv allocate: " + t.getClass().getSimpleName() + " " + t.getMessage()); }
        try { log("nv capture bind: " + org.lwjgl.opengl.NVVideoCaptureUtil.glBindVideoCaptureDeviceNV(0, 0L)); }
        catch (Throwable t) { log("nv capture bind: " + t.getClass().getSimpleName() + " " + t.getMessage()); }
        try { log("nv capture enumerate: " + org.lwjgl.opengl.NVVideoCaptureUtil.glEnumerateVideoCaptureDevicesNV(null)); }
        catch (Throwable t) { log("nv capture enumerate: " + t.getClass().getSimpleName() + " " + t.getMessage()); }
    }
}

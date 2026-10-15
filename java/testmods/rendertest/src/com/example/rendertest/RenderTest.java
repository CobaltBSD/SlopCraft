/* RenderTest - a Forge mod that draws the way mods draw past vanilla's GlStateManager, as the acceptance test for the
 * layer's drawing (docs/manual ch. 19: framebuffers, OpenGL past 1.4, the drawing's light, mods' layers on players,
 * re-skinned mobs).
 *
 * Written against the real Forge API. It writes config/rendertest.txt: what the GL capabilities say, one line the
 * first time each of its drawings and events runs, and the counts. What a screenshot shows:
 *
 *   over the HUD, left to right at the top (scaled pixels):
 *     (10, 10)  64x64  a Framebuffer of its own, cleared red, its left half drawn blue into it, then drawn here
 *     (90, 10)  60x60  a magenta square from a GL15 vertex buffer, drawn with glDrawArrays
 *     (170, 10) 60x60  a yellow square drawn through a GL20 program whose fragment shader writes yellow
 *     (250, 10) 60x60  the frame's own pixels (Minecraft.getFramebuffer's texture) under the HUD, shrunk
 *     (330, 10) 60x60  a yellow square from a display list that holds the mod's own glUseProgram calls
 *     (40, 120)        vanilla's pig model, lit as a screen lights one (its boxes are display lists)
 *   in the world, three blocks south of the player and above its eyes (RenderWorldLastEvent, the light map on):
 *     a white quad at full light (east, on the left of the screen), one at no light (west, dark at night), and
 *     between them one whose vertices carry their own light (bright at the top, dark at the bottom)
 *   on every player: a green box above the head (a layer added to both of RenderManager.getSkinMap's renderers),
 *     on every zombie a magenta one (a layer added to vanilla's RenderZombie, which the engine draws the zombie with)
 *   rendertest:big_spider: a spider twice the size, in the cave spider's skin (a RenderSpider of its own with a
 *     preRenderCallback and a getEntityTexture), red when hurt
 *   in first person: no item in the main hand while it holds a stick (RenderSpecificHandEvent cancelled) */
package com.example.rendertest;

import java.io.File;
import java.io.FileWriter;
import java.nio.FloatBuffer;
import java.util.Map;
import java.util.TreeMap;

import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.BufferBuilder;
import net.minecraft.client.renderer.GlStateManager;
import net.minecraft.client.renderer.OpenGlHelper;
import net.minecraft.client.renderer.Tessellator;
import net.minecraft.client.renderer.entity.RenderLivingBase;
import net.minecraft.client.renderer.entity.RenderManager;
import net.minecraft.client.renderer.entity.RenderPlayer;
import net.minecraft.client.renderer.entity.RenderSpider;
import net.minecraft.client.renderer.entity.layers.LayerRenderer;
import net.minecraft.client.renderer.vertex.DefaultVertexFormats;
import net.minecraft.client.shader.Framebuffer;
import net.minecraft.entity.EntityLivingBase;
import net.minecraft.entity.monster.EntitySpider;
import net.minecraft.entity.player.EntityPlayer;
import net.minecraft.init.Items;
import net.minecraft.util.EnumHand;
import net.minecraft.util.ResourceLocation;
import net.minecraft.world.World;
import net.minecraftforge.client.event.RenderGameOverlayEvent;
import net.minecraftforge.client.event.RenderHandEvent;
import net.minecraftforge.client.event.RenderLivingEvent;
import net.minecraftforge.client.event.RenderPlayerEvent;
import net.minecraftforge.client.event.RenderSpecificHandEvent;
import net.minecraftforge.client.event.RenderWorldLastEvent;
import net.minecraftforge.common.MinecraftForge;
import net.minecraftforge.fml.client.registry.RenderingRegistry;
import net.minecraftforge.fml.common.Mod;
import net.minecraftforge.fml.common.event.FMLInitializationEvent;
import net.minecraftforge.fml.common.event.FMLPostInitializationEvent;
import net.minecraftforge.fml.common.event.FMLPreInitializationEvent;
import net.minecraftforge.fml.common.event.FMLServerStoppingEvent;
import net.minecraftforge.fml.common.eventhandler.SubscribeEvent;
import net.minecraftforge.fml.common.registry.EntityRegistry;

import org.lwjgl.opengl.ContextCapabilities;
import org.lwjgl.opengl.GL11;
import org.lwjgl.opengl.GL15;
import org.lwjgl.opengl.GL20;
import org.lwjgl.opengl.GLContext;

@Mod(modid = RenderTest.MODID, name = "RenderTest", version = "1.0.0")
public class RenderTest {
    public static final String MODID = "rendertest";

    private static File out;
    private static final Map<String, Integer> COUNTS = new TreeMap<>();

    /** a spider of the mod's own, which its own renderer draws */
    public static class EntityBigSpider extends EntitySpider {
        public EntityBigSpider(World w) { super(w); }
    }

    /** vanilla's spider renderer, the mob twice the size and in the cave spider's skin */
    public static class RenderBigSpider extends RenderSpider<EntityBigSpider> {
        private static final ResourceLocation SKIN = new ResourceLocation("textures/entity/spider/cave_spider.png");
        public RenderBigSpider(RenderManager m) { super(m); }
        @Override protected void preRenderCallback(EntityBigSpider e, float partial) {
            seen("preRenderCallback", "big_spider");
            GlStateManager.scale(2.0F, 2.0F, 2.0F);
        }
        @Override protected ResourceLocation getEntityTexture(EntityBigSpider e) { return SKIN; }
    }

    /** a green box above a player's head */
    public static class LayerHat implements LayerRenderer<EntityLivingBase> {
        private final RenderPlayer renderer;
        LayerHat(RenderPlayer r) { this.renderer = r; }
        @Override public void doRenderLayer(EntityLivingBase e, float limbSwing, float limbAmount, float partial, float age,
                                            float headYaw, float headPitch, float scale) {
            seen("playerLayer", e.getName());
            GlStateManager.pushMatrix();
            this.renderer.getMainModel().bipedHead.postRender(scale);
            GlStateManager.disableTexture2D();
            GlStateManager.disableLighting();
            box(-0.25, -1.0, -0.25, 0.25, -0.5, 0.25, 0.1F, 0.9F, 0.1F);
            GlStateManager.enableLighting();
            GlStateManager.enableTexture2D();
            GlStateManager.popMatrix();
        }
        @Override public boolean shouldCombineTextures() { return false; }
    }

    @Mod.EventHandler
    public void preInit(FMLPreInitializationEvent e) {
        out = new File(e.getModConfigurationDirectory(), "rendertest.txt");
        out.delete();
        MinecraftForge.EVENT_BUS.register(this);
        EntityRegistry.registerModEntity(new ResourceLocation(MODID, "big_spider"), EntityBigSpider.class, "big_spider", 0, this, 64, 3, true);
        RenderingRegistry.registerEntityRenderingHandler(EntityBigSpider.class, RenderBigSpider::new);
    }

    @Mod.EventHandler
    public void postInit(FMLPostInitializationEvent e) {
        for (RenderPlayer r : Minecraft.getMinecraft().getRenderManager().getSkinMap().values()) r.addLayer(new LayerHat(r));
        write("layers added to " + Minecraft.getMinecraft().getRenderManager().getSkinMap().size() + " player renderers");
        // and to vanilla's zombie renderer: a box above every zombie's head, which the engine draws
        net.minecraft.client.renderer.entity.Render<?> z = Minecraft.getMinecraft().getRenderManager()
            .getEntityClassRenderObject(net.minecraft.entity.monster.EntityZombie.class);
        if (z instanceof net.minecraft.client.renderer.entity.RenderBiped) {
            final net.minecraft.client.renderer.entity.RenderBiped<?> rb = (net.minecraft.client.renderer.entity.RenderBiped<?>) z;
            rb.addLayer(new LayerRenderer<EntityLivingBase>() {
                @Override public void doRenderLayer(EntityLivingBase e, float a, float b, float c, float d, float f, float g, float scale) {
                    seen("zombieLayer", e.getClass().getSimpleName());
                    GlStateManager.pushMatrix();
                    ((net.minecraft.client.model.ModelBiped) rb.getMainModel()).bipedHead.postRender(scale);
                    GlStateManager.disableTexture2D();
                    GlStateManager.disableLighting();
                    box(-0.25, -1.0, -0.25, 0.25, -0.5, 0.25, 0.9F, 0.1F, 0.9F);
                    GlStateManager.enableLighting();
                    GlStateManager.enableTexture2D();
                    GlStateManager.popMatrix();
                }
                @Override public boolean shouldCombineTextures() { return false; }
            });
            write("a layer added to vanilla's zombie renderer");
        }
    }

    @Mod.EventHandler
    public void stopping(FMLServerStoppingEvent e) {
        StringBuilder b = new StringBuilder("counts");
        for (Map.Entry<String, Integer> c : COUNTS.entrySet()) b.append(' ').append(c.getKey()).append('=').append(c.getValue());
        write(b.toString());
    }

    static synchronized void seen(String name, String what) {
        Integer n = COUNTS.get(name);
        COUNTS.put(name, n == null ? 1 : n + 1);
        if (n == null) write(name + " " + what);
    }

    static synchronized void write(String line) {
        try (FileWriter w = new FileWriter(out, true)) { w.write(line + "\n"); }
        catch (Exception ex) { /* nowhere to say it */ }
    }

    /* ---- the capabilities, once */
    private static boolean capsLogged;

    private static void caps() {
        if (capsLogged) return;
        capsLogged = true;
        ContextCapabilities c = GLContext.getCapabilities();
        write("gl " + GL11.glGetString(GL11.GL_VERSION) + " OpenGL15=" + c.OpenGL15 + " OpenGL20=" + c.OpenGL20 + " OpenGL30=" + c.OpenGL30
              + " ARB_framebuffer_object=" + c.GL_ARB_framebuffer_object + " EXT_framebuffer_object=" + c.GL_EXT_framebuffer_object);
        write("helper framebufferSupported=" + OpenGlHelper.framebufferSupported + " isFramebufferEnabled=" + OpenGlHelper.isFramebufferEnabled()
              + " vboSupported=" + OpenGlHelper.vboSupported + " useVbo=" + OpenGlHelper.useVbo() + " shadersSupported=" + OpenGlHelper.shadersSupported);
        Framebuffer main = Minecraft.getMinecraft().getFramebuffer();
        write("main framebuffer object=" + main.framebufferObject + " " + main.framebufferWidth + "x" + main.framebufferHeight);
        // an extension the context reports missing: LWJGL's "Function is not supported"
        try {
            if (!c.GL_NV_path_rendering) { org.lwjgl.opengl.NVPathRendering.glGenPathsNV(1); write("NV_path_rendering missing, but the call went through"); }
            else write("NV_path_rendering present");
        } catch (IllegalStateException ex) { write("NV_path_rendering missing: " + ex.getMessage()); }
    }

    /* ---- over the HUD */
    private Framebuffer fb;
    private int vbo, program, list;
    private final net.minecraft.client.model.ModelPig pig = new net.minecraft.client.model.ModelPig();

    @SubscribeEvent
    public void hud(RenderGameOverlayEvent.Post e) {
        if (e.getType() != RenderGameOverlayEvent.ElementType.ALL) return;
        caps();
        Minecraft mc = Minecraft.getMinecraft();
        // a framebuffer of the mod's own: cleared red, its left half blue
        if (OpenGlHelper.isFramebufferEnabled()) {
            if (fb == null) { fb = new Framebuffer(64, 64, true); fb.setFramebufferColor(1.0F, 0.0F, 0.0F, 1.0F); }
            fb.framebufferClear();
            fb.bindFramebuffer(true);
            GlStateManager.matrixMode(GL11.GL_PROJECTION);
            GlStateManager.pushMatrix();
            GlStateManager.loadIdentity();
            GlStateManager.ortho(0.0, 64.0, 64.0, 0.0, -1.0, 1.0);
            GlStateManager.matrixMode(GL11.GL_MODELVIEW);
            GlStateManager.pushMatrix();
            GlStateManager.loadIdentity();
            GlStateManager.disableTexture2D();
            GlStateManager.disableDepth();
            quadColor(0, 0, 32, 64, 0.0F, 0.0F, 1.0F);
            GlStateManager.enableTexture2D();
            GlStateManager.popMatrix();
            GlStateManager.matrixMode(GL11.GL_PROJECTION);
            GlStateManager.popMatrix();
            GlStateManager.matrixMode(GL11.GL_MODELVIEW);
            mc.getFramebuffer().bindFramebuffer(true);
            fb.bindFramebufferTexture();
            GlStateManager.color(1.0F, 1.0F, 1.0F, 1.0F);
            quadTex(10, 10, 74, 74);
            fb.unbindFramebufferTexture();
            GlStateManager.enableDepth();
            seen("framebuffer", "drawn at 10,10");
        }
        // a vertex buffer: four magenta vertices, drawn with the client arrays over it
        try {
            if (vbo == 0) {
                vbo = GL15.glGenBuffers();
                FloatBuffer b = org.lwjgl.BufferUtils.createFloatBuffer(4 * 6);
                float[][] v = {{90, 10}, {90, 70}, {150, 70}, {150, 10}};
                for (float[] p : v) b.put(p[0]).put(p[1]).put(0.0F).put(1.0F).put(0.0F).put(1.0F);
                b.flip();
                GL15.glBindBuffer(GL15.GL_ARRAY_BUFFER, vbo);
                GL15.glBufferData(GL15.GL_ARRAY_BUFFER, b, GL15.GL_STATIC_DRAW);
                GL15.glBindBuffer(GL15.GL_ARRAY_BUFFER, 0);
            }
            GlStateManager.disableTexture2D();
            GL15.glBindBuffer(GL15.GL_ARRAY_BUFFER, vbo);
            GL11.glEnableClientState(GL11.GL_VERTEX_ARRAY);
            GL11.glEnableClientState(GL11.GL_COLOR_ARRAY);
            GL11.glVertexPointer(3, GL11.GL_FLOAT, 24, 0L);
            GL11.glColorPointer(3, GL11.GL_FLOAT, 24, 12L);
            GL11.glDrawArrays(GL11.GL_QUADS, 0, 4);
            GL11.glDisableClientState(GL11.GL_COLOR_ARRAY);
            GL11.glDisableClientState(GL11.GL_VERTEX_ARRAY);
            GL15.glBindBuffer(GL15.GL_ARRAY_BUFFER, 0);
            GlStateManager.enableTexture2D();
            seen("vbo", "drawn at 90,10");
        } catch (Throwable t) { seen("vboFailed", t.toString()); }
        // a GLSL program that colours everything yellow
        try {
            if (program == 0) {
                int vs = GL20.glCreateShader(GL20.GL_VERTEX_SHADER), fs = GL20.glCreateShader(GL20.GL_FRAGMENT_SHADER);
                GL20.glShaderSource(vs, "void main() { gl_Position = ftransform(); }");
                GL20.glShaderSource(fs, "void main() { gl_FragColor = vec4(1.0, 1.0, 0.0, 1.0); }");
                GL20.glCompileShader(vs);
                GL20.glCompileShader(fs);
                program = GL20.glCreateProgram();
                GL20.glAttachShader(program, vs);
                GL20.glAttachShader(program, fs);
                GL20.glLinkProgram(program);
                write("program link status " + GL20.glGetProgrami(program, GL20.GL_LINK_STATUS));
            }
            GL20.glUseProgram(program);
            GlStateManager.disableTexture2D();
            quadColor(170, 10, 230, 70, 1.0F, 1.0F, 1.0F);
            GlStateManager.enableTexture2D();
            GL20.glUseProgram(0);
            seen("shader", "drawn at 170,10");
        } catch (Throwable t) { seen("shaderFailed", t.toString()); }
        // a display list holding the mod's own GL: its program used around a quad the list draws (yellow, again)
        try {
            if (list == 0 && program != 0) {
                list = net.minecraft.client.renderer.GLAllocation.generateDisplayLists(1);
                GlStateManager.glNewList(list, GL11.GL_COMPILE);
                GL20.glUseProgram(program);
                GlStateManager.disableTexture2D();
                quadColor(330, 10, 390, 70, 1.0F, 1.0F, 1.0F);
                GlStateManager.enableTexture2D();
                GL20.glUseProgram(0);
                GlStateManager.glEndList();
            }
            if (list != 0) { GlStateManager.callList(list); seen("displayList", "drawn at 330,10"); }
        } catch (Throwable t) { seen("displayListFailed", t.toString()); }
        // a model on the HUD, lit as a screen lights one: vanilla's pig, whose boxes are display lists
        GlStateManager.pushMatrix();
        GlStateManager.enableDepth();
        GlStateManager.translate(40.0F, 120.0F, 50.0F);
        GlStateManager.scale(-30.0F, 30.0F, 30.0F);
        GlStateManager.rotate(180.0F, 0.0F, 0.0F, 1.0F);
        GlStateManager.rotate(135.0F, 0.0F, 1.0F, 0.0F);
        net.minecraft.client.renderer.RenderHelper.enableGUIStandardItemLighting();
        mc.getTextureManager().bindTexture(new ResourceLocation("textures/entity/pig/pig.png"));
        pig.render(null, 0.0F, 0.0F, 0.0F, 0.0F, 0.0F, 0.0625F);
        net.minecraft.client.renderer.RenderHelper.disableStandardItemLighting();
        GlStateManager.disableDepth();
        GlStateManager.popMatrix();
        seen("guiModel", "pig at 40,120");
        // the frame's pixels, as a mod reads them from the main framebuffer's texture
        if (OpenGlHelper.isFramebufferEnabled()) {
            mc.getFramebuffer().bindFramebufferTexture();
            GlStateManager.color(1.0F, 1.0F, 1.0F, 1.0F);
            quadTex(250, 10, 310, 70);
            mc.getFramebuffer().unbindFramebufferTexture();
            seen("mainTexture", "drawn at 250,10");
        }
    }

    /* ---- in the world: the light map */
    @SubscribeEvent
    public void world(RenderWorldLastEvent e) {
        Minecraft mc = Minecraft.getMinecraft();
        GlStateManager.disableTexture2D();
        GlStateManager.disableCull();
        GlStateManager.color(1.0F, 1.0F, 1.0F, 1.0F);
        mc.entityRenderer.enableLightmap();
        OpenGlHelper.setLightmapTextureCoords(OpenGlHelper.lightmapTexUnit, 240.0F, 240.0F);
        worldQuad(0.6, 1.6, 2.4, 3.4, 1.0F);
        OpenGlHelper.setLightmapTextureCoords(OpenGlHelper.lightmapTexUnit, 0.0F, 0.0F);
        worldQuad(-1.6, -0.6, 2.4, 3.4, 1.0F);
        // each vertex its own light: full at the top, none at the bottom
        Tessellator t = Tessellator.getInstance();
        BufferBuilder b = t.getBuffer();
        b.begin(GL11.GL_QUADS, DefaultVertexFormats.PARTICLE_POSITION_TEX_COLOR_LMAP);
        b.pos(-0.4, 2.4, 3.0).tex(0, 0).color(1.0F, 1.0F, 1.0F, 1.0F).lightmap(0, 0).endVertex();
        b.pos(-0.4, 3.4, 3.0).tex(0, 0).color(1.0F, 1.0F, 1.0F, 1.0F).lightmap(240, 240).endVertex();
        b.pos(0.4, 3.4, 3.0).tex(0, 0).color(1.0F, 1.0F, 1.0F, 1.0F).lightmap(240, 240).endVertex();
        b.pos(0.4, 2.4, 3.0).tex(0, 0).color(1.0F, 1.0F, 1.0F, 1.0F).lightmap(0, 0).endVertex();
        t.draw();
        mc.entityRenderer.disableLightmap();
        GlStateManager.enableCull();
        GlStateManager.enableTexture2D();
        seen("lightmap", "quads drawn");
    }

    /* ---- the players and the hand */
    @SubscribeEvent public void playerPre(RenderPlayerEvent.Pre e) { seen("RenderPlayerEvent.Pre", e.getEntityPlayer().getName() + " " + (e.getRenderer() != null)); }
    @SubscribeEvent public void playerPost(RenderPlayerEvent.Post e) { seen("RenderPlayerEvent.Post", e.getEntityPlayer().getName()); }
    @SubscribeEvent public void livingPre(RenderLivingEvent.Pre<?> e) { seen("RenderLivingEvent.Pre", e.getEntity().getClass().getSimpleName()); }
    @SubscribeEvent public void hand(RenderHandEvent e) { seen("RenderHandEvent", "pass " + e.getRenderPass()); }
    @SubscribeEvent public void specificHand(RenderSpecificHandEvent e) {
        seen("RenderSpecificHandEvent." + e.getHand(), e.getItemStack().getItem().getRegistryName() + " equip " + e.getEquipProgress());
        if (e.getHand() == EnumHand.MAIN_HAND && e.getItemStack().getItem() == Items.STICK) { e.setCanceled(true); seen("handCancelled", "stick"); }
    }

    /* ---- drawing helpers */
    static void quadColor(double x0, double y0, double x1, double y1, float r, float g, float bl) {
        Tessellator t = Tessellator.getInstance();
        BufferBuilder b = t.getBuffer();
        b.begin(GL11.GL_QUADS, DefaultVertexFormats.POSITION_COLOR);
        b.pos(x0, y0, 0).color(r, g, bl, 1.0F).endVertex();
        b.pos(x0, y1, 0).color(r, g, bl, 1.0F).endVertex();
        b.pos(x1, y1, 0).color(r, g, bl, 1.0F).endVertex();
        b.pos(x1, y0, 0).color(r, g, bl, 1.0F).endVertex();
        t.draw();
    }

    static void quadTex(double x0, double y0, double x1, double y1) {
        Tessellator t = Tessellator.getInstance();
        BufferBuilder b = t.getBuffer();
        b.begin(GL11.GL_QUADS, DefaultVertexFormats.POSITION_TEX);
        b.pos(x0, y0, 0).tex(0, 1).endVertex();
        b.pos(x0, y1, 0).tex(0, 0).endVertex();
        b.pos(x1, y1, 0).tex(1, 0).endVertex();
        b.pos(x1, y0, 0).tex(1, 1).endVertex();
        t.draw();
    }

    static void worldQuad(double x0, double x1, double y0, double y1, float c) {
        Tessellator t = Tessellator.getInstance();
        BufferBuilder b = t.getBuffer();
        b.begin(GL11.GL_QUADS, DefaultVertexFormats.POSITION_COLOR);
        b.pos(x0, y0, 3.0).color(c, c, c, 1.0F).endVertex();
        b.pos(x0, y1, 3.0).color(c, c, c, 1.0F).endVertex();
        b.pos(x1, y1, 3.0).color(c, c, c, 1.0F).endVertex();
        b.pos(x1, y0, 3.0).color(c, c, c, 1.0F).endVertex();
        t.draw();
    }

    static void box(double x0, double y0, double z0, double x1, double y1, double z1, float r, float g, float bl) {
        Tessellator t = Tessellator.getInstance();
        BufferBuilder b = t.getBuffer();
        b.begin(GL11.GL_QUADS, DefaultVertexFormats.POSITION_COLOR);
        double[][] f = {
            {x0, y0, z0, x1, y0, z0, x1, y1, z0, x0, y1, z0}, {x0, y0, z1, x0, y1, z1, x1, y1, z1, x1, y0, z1},
            {x0, y0, z0, x0, y1, z0, x0, y1, z1, x0, y0, z1}, {x1, y0, z0, x1, y0, z1, x1, y1, z1, x1, y1, z0},
            {x0, y0, z0, x0, y0, z1, x1, y0, z1, x1, y0, z0}, {x0, y1, z0, x1, y1, z0, x1, y1, z1, x0, y1, z1}};
        for (double[] q : f) for (int i = 0; i < 12; i += 3) b.pos(q[i], q[i + 1], q[i + 2]).color(r, g, bl, 1.0F).endVertex();
        t.draw();
    }
}

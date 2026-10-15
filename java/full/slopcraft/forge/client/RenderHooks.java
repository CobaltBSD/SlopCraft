/* RenderHooks - Forge's part in the engine's drawing of the living things it draws itself: its players, and vanilla's
 * mobs (src/render_mobs.c rl_do_render, render_player.c, render_entities.c render_hand; src/forge/forge_ext.c).
 *
 *  - RenderPlayerEvent.Pre / Post around RenderPlayer.doRender, RenderLivingEvent.Pre / Post around
 *    RenderLivingBase.doRender, posted where Forge's patches post them: a cancelled Pre draws nothing (the engine
 *    skips the player or the mob), and what a handler draws is drawn where the event is posted - at the camera's
 *    matrix, the thing's position relative to it in the event;
 *  - the layers a mod added to the renderer of the thing's kind - a player's skin map renderer (RenderManager.
 *    getSkinMap), a vanilla mob's renderer (RenderManager.getEntityClassRenderObject) - drawn after the engine's own
 *    layers, at the model's matrix, the renderer's model posed as vanilla's doRender poses it (the engine's own
 *    drawing posed its own model the same way, from the same state); a vanilla layer a mod took out of a player's
 *    renderer is not drawn by the engine either;
 *  - RenderHandEvent around the hand, RenderSpecificHandEvent before each hand's item, cancellable, with what a
 *    handler draws in the hand's projection.
 *
 * Each is asked of Java only while it can do anything: gate() tells the engine, once a frame, which events have a
 * handler and which kinds have layers of a mod's. A recording comes back as {int[] ops, float[] f, String[]
 * strings, Boolean cancelled} (Draw.recordHere), which the engine replays at once. */
package slopcraft.forge.client;

import java.util.List;

import net.minecraft.client.Minecraft;
import net.minecraft.client.entity.AbstractClientPlayer;
import net.minecraft.client.renderer.entity.Render;
import net.minecraft.client.renderer.entity.RenderLivingBase;
import net.minecraft.client.renderer.entity.RenderPlayer;
import net.minecraft.client.renderer.entity.layers.LayerRenderer;
import net.minecraft.entity.Entity;
import net.minecraft.entity.EntityLivingBase;
import net.minecraftforge.common.MinecraftForge;
import slopcraft.forge.Host;

public final class RenderHooks {
    private RenderHooks() {}

    /* gate()'s flags */
    static final int PLAYER_EVENTS = 1, LIVING_EVENTS = 2, HAND_EVENT = 4, SPECIFIC_HAND_EVENT = 8, PLAYER_LAYERS = 16;

    /** vanilla's own layers of RenderPlayer, in the order its constructor adds them (and the engine draws them) */
    private static final String[] PLAYER_LAYER_CLASSES = {
        "net.minecraft.client.renderer.entity.layers.LayerBipedArmor", "net.minecraft.client.renderer.entity.layers.LayerHeldItem",
        "net.minecraft.client.renderer.entity.layers.LayerArrow", "net.minecraft.client.renderer.entity.layers.LayerDeadmau5Head",
        "net.minecraft.client.renderer.entity.layers.LayerCape", "net.minecraft.client.renderer.entity.layers.LayerCustomHead",
        "net.minecraft.client.renderer.entity.layers.LayerElytra", "net.minecraft.client.renderer.entity.layers.LayerEntityOnShoulder"};

    /** a layer of vanilla's own, which the engine draws itself */
    private static boolean vanilla(LayerRenderer<?> l) { return l != null && l.getClass().getName().startsWith("net.minecraft."); }

    /** once a frame: {flags, the vanilla layers present in the player's renderers (a bit each, PLAYER_LAYER_CLASSES'
     *  order), then the EntityList ids of vanilla's kinds whose renderer has a mod's layers} */
    static int[] gate() {
        int flags = 0;
        try {
            net.minecraftforge.fml.common.eventhandler.EventBus bus = MinecraftForge.EVENT_BUS;
            if (bus.hasListeners(net.minecraftforge.client.event.RenderPlayerEvent.Pre.class)
                || bus.hasListeners(net.minecraftforge.client.event.RenderPlayerEvent.Post.class)) flags |= PLAYER_EVENTS;
            if (bus.hasListeners(net.minecraftforge.client.event.RenderLivingEvent.Pre.class)
                || bus.hasListeners(net.minecraftforge.client.event.RenderLivingEvent.Post.class)) flags |= LIVING_EVENTS;
            if (bus.hasListeners(net.minecraftforge.client.event.RenderHandEvent.class)) flags |= HAND_EVENT;
            if (bus.hasListeners(net.minecraftforge.client.event.RenderSpecificHandEvent.class)) flags |= SPECIFIC_HAND_EVENT;
        } catch (Throwable t) { /* the bus not up yet */ }
        Minecraft mc = Minecraft.getMinecraft();
        net.minecraft.client.renderer.entity.RenderManager rm = mc == null ? null : mc.getRenderManager();
        int present = 0xFF;
        java.util.List<Integer> kinds = new java.util.ArrayList<>();
        if (rm != null) {
            int have = 0;
            for (RenderPlayer r : rm.getSkinMap().values()) {
                for (LayerRenderer<?> l : r.sc_layers()) {
                    if (!vanilla(l)) flags |= PLAYER_LAYERS;
                    else for (int i = 0; i < PLAYER_LAYER_CLASSES.length; i++) if (l.getClass().getName().equals(PLAYER_LAYER_CLASSES[i])) have |= 1 << i;
                }
            }
            present = have;
            for (java.util.Map.Entry<Class<? extends Entity>, Render<? extends Entity>> e : rm.entityRenderMap.entrySet()) {
                if (!(e.getValue() instanceof RenderLivingBase) || !e.getKey().getName().startsWith("net.minecraft.")) continue;
                boolean mod = false;
                for (Object l : ((RenderLivingBase<?>) e.getValue()).sc_layers()) if (!vanilla((LayerRenderer<?>) l)) { mod = true; break; }
                if (!mod) continue;
                int id = net.minecraft.entity.EntityList.getID(e.getKey());
                if (id > 0) kinds.add(id);
            }
        }
        int[] out = new int[2 + kinds.size()];
        out[0] = flags;
        out[1] = present;
        for (int i = 0; i < kinds.size(); i++) out[2 + i] = kinds.get(i);
        return out;
    }

    private static Entity view(int id) {
        Minecraft mc = Minecraft.getMinecraft();
        if (mc == null || mc.world == null) return null;
        return slopcraft.forge.Peers.view(mc.world, id);
    }

    /** RenderPlayerEvent (player) or RenderLivingEvent, Pre (phase 0) or Post, for the engine's entity id drawn at
     *  (x, y, z) from the camera */
    @SuppressWarnings({"unchecked", "rawtypes"})
    static Object[] event(int id, boolean player, int phase, double x, double y, double z, float partial) {
        Entity e = view(id);
        if (!(e instanceof EntityLivingBase)) return null;
        Render r = Minecraft.getMinecraft().getRenderManager().getEntityRenderObject(e);
        if (player && !(r instanceof RenderPlayer && e instanceof net.minecraft.entity.player.EntityPlayer)) return null;
        final boolean[] cancelled = {false};
        Object[] rec = Draw.recordHere(() -> {
            net.minecraftforge.fml.common.eventhandler.Event ev;
            if (player) {
                net.minecraft.entity.player.EntityPlayer p = (net.minecraft.entity.player.EntityPlayer) e;
                ev = phase == 0 ? new net.minecraftforge.client.event.RenderPlayerEvent.Pre(p, (RenderPlayer) r, partial, x, y, z)
                                : new net.minecraftforge.client.event.RenderPlayerEvent.Post(p, (RenderPlayer) r, partial, x, y, z);
            } else {
                RenderLivingBase rl = r instanceof RenderLivingBase ? (RenderLivingBase) r : null;
                ev = phase == 0 ? new net.minecraftforge.client.event.RenderLivingEvent.Pre((EntityLivingBase) e, rl, partial, x, y, z)
                                : new net.minecraftforge.client.event.RenderLivingEvent.Post((EntityLivingBase) e, rl, partial, x, y, z);
            }
            cancelled[0] = MinecraftForge.EVENT_BUS.post(ev);
        });
        rec[3] = cancelled[0];
        return rec;
    }

    private static final java.util.Set<Class<?>> FAILED = java.util.Collections.newSetFromMap(new java.util.concurrent.ConcurrentHashMap<>());
    private static java.lang.reflect.Method setModelVisibilities;

    /** the layers a mod added to the renderer of the engine's entity id, at the model's matrix: the model posed as
     *  RenderLivingBase.doRender poses it (limbSwing ... scale are the engine's values for the same) */
    @SuppressWarnings({"unchecked", "rawtypes"})
    static Object[] layers(int id, float limbSwing, float limbAmount, float partial, float age, float headYaw, float headPitch, float scale) {
        Entity ent = view(id);
        if (!(ent instanceof EntityLivingBase)) return null;
        EntityLivingBase e = (EntityLivingBase) ent;
        Render rr = Minecraft.getMinecraft().getRenderManager().getEntityRenderObject(e);
        if (!(rr instanceof RenderLivingBase)) return null;
        RenderLivingBase r = (RenderLivingBase) rr;
        List<LayerRenderer> all = r.sc_layers();
        boolean any = false;
        for (LayerRenderer l : all) if (!vanilla(l)) { any = true; break; }
        if (!any) return null;
        return Draw.recordHere(() -> {
            net.minecraft.client.model.ModelBase m = r.getMainModel();
            if (m != null) {
                m.swingProgress = e.getSwingProgress(partial);
                m.isRiding = e.isRiding() && e.getRidingEntity() != null && e.getRidingEntity().shouldRiderSit();
                m.isChild = e.isChild();
                if (r instanceof RenderPlayer && e instanceof AbstractClientPlayer) visibilities((RenderPlayer) r, (AbstractClientPlayer) e);
                m.setLivingAnimations(e, limbSwing, limbAmount, partial);
                m.setRotationAngles(limbSwing, limbAmount, age, headYaw, headPitch, scale, e);
            }
            for (LayerRenderer l : all) {
                if (vanilla(l)) continue;
                try {
                    Draw.color(1.0F, 1.0F, 1.0F, 1.0F);
                    boolean flash = r.sc_setBrightness(e, partial, l.shouldCombineTextures());
                    l.doRenderLayer(e, limbSwing, limbAmount, partial, age, headYaw, headPitch, scale);
                    if (flash) r.sc_unsetBrightness();
                } catch (Throwable t) {
                    net.minecraft.client.renderer.Tessellator.getInstance().getBuffer().sc_abandon();
                    if (FAILED.add(l.getClass())) { Host.log(1, "forge: the layer " + l.getClass().getName() + " failed: " + t); Host.logThrowable(t); }
                }
            }
        });
    }

    /** RenderPlayer.setModelVisibilities (vanilla's private method: the parts the skin shows, the arm poses) */
    private static void visibilities(RenderPlayer r, AbstractClientPlayer p) {
        try {
            if (setModelVisibilities == null) {
                for (java.lang.reflect.Method m : RenderPlayer.class.getDeclaredMethods()) {
                    if ((m.getName().equals("func_177137_d") || m.getName().equals("setModelVisibilities")) && m.getParameterCount() == 1) {
                        m.setAccessible(true);
                        setModelVisibilities = m;
                    }
                }
            }
            if (setModelVisibilities != null) setModelVisibilities.invoke(r, p);
        } catch (Throwable t) { /* the model as it was */ }
    }

    /** RenderHandEvent (hand -1) or RenderSpecificHandEvent (0 the main hand, 1 the off hand, the stack as NBT) */
    static Object[] hand(int hand, float partial, float pitch, float swing, float equip, byte[] stack) {
        Minecraft mc = Minecraft.getMinecraft();
        final boolean[] cancelled = {false};
        Object[] rec = Draw.recordHere(() -> {
            if (hand < 0) cancelled[0] = MinecraftForge.EVENT_BUS.post(new net.minecraftforge.client.event.RenderHandEvent(mc.renderGlobal, partial, 2));
            else {
                net.minecraft.item.ItemStack s = stack == null ? net.minecraft.item.ItemStack.EMPTY : slopcraft.forge.Bridge.stackFromNbt(stack);
                cancelled[0] = MinecraftForge.EVENT_BUS.post(new net.minecraftforge.client.event.RenderSpecificHandEvent(
                    hand == 0 ? net.minecraft.util.EnumHand.MAIN_HAND : net.minecraft.util.EnumHand.OFF_HAND, partial, pitch, swing, equip, s));
            }
        });
        rec[3] = cancelled[0];
        return rec;
    }
}

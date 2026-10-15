/* net.minecraftforge.fml.client.registry.RenderingRegistry, bridged. The registry keeps the factories exactly as Forge
 * does; RenderManager's constructor makes the renderers of them. A Forge mob whose renderer is the mod's own living
 * renderer (sc_rendersItself: its own ModelBase, or a vanilla mob renderer it extends with its own model, layers,
 * scale or skin) is drawn by that renderer (slopcraft.forge.client.Draw's entity pass), as in Forge; one handed a
 * vanilla renderer as it is is drawn by the engine as the vanilla type its class extends, with the skin
 * slopcraft.forge.Registrar asks sc_texture for: the factory builds the Render (against a RenderManager that is only
 * a placeholder) and the Render's own getEntityTexture names it.
 * The whole of Forge's API for the class. */
package net.minecraftforge.fml.client.registry;

import java.lang.reflect.Method;
import java.util.HashMap;
import java.util.Map;

import net.minecraft.client.renderer.entity.Render;
import net.minecraft.client.renderer.entity.RenderManager;
import net.minecraft.entity.Entity;
import net.minecraft.util.ResourceLocation;

public class RenderingRegistry {
    private static final RenderingRegistry INSTANCE = new RenderingRegistry();

    private final Map<Class<? extends Entity>, IRenderFactory<? extends Entity>> entityRenderers = new HashMap<>();
    private final Map<Class<? extends Entity>, Render<? extends Entity>> entityRenderersOld = new HashMap<>();

    @Deprecated
    public static void registerEntityRenderingHandler(Class<? extends Entity> entityClass, Render<? extends Entity> renderer) {
        INSTANCE.entityRenderersOld.put(entityClass, renderer);
    }

    @Deprecated
    public static void loadEntityRenderers(Map<Class<? extends Entity>, Render<? extends Entity>> entityRenderMap) {
        entityRenderMap.putAll(INSTANCE.entityRenderersOld);
    }

    public static <T extends Entity> void registerEntityRenderingHandler(Class<T> entityClass, IRenderFactory<? super T> renderFactory) {
        INSTANCE.entityRenderers.put(entityClass, renderFactory);
    }

    public static void loadEntityRenderers(RenderManager manager, Map<Class<? extends Entity>, Render<? extends Entity>> renderMap) {
        for (Map.Entry<Class<? extends Entity>, IRenderFactory<? extends Entity>> e : INSTANCE.entityRenderers.entrySet()) {
            try {
                Render<? extends Entity> r = e.getValue().createRenderFor(manager);
                if (r != null) renderMap.put(e.getKey(), r);
            } catch (Throwable t) {
                slopcraft.forge.Host.log(1, "forge: the renderer factory for " + e.getKey().getName() + " failed: " + t
                                            + (t.getCause() != null && t.getCause() != t ? " <- " + t.getCause() : ""));
            }
        }
    }

    /* ---- SlopCraft: the skin the mod's renderer gives an instance of the class, as "namespace:path"; null when the
     * mod registered no renderer for it or the renderer would not say */
    public static String sc_texture(Class<? extends Entity> cls, Entity instance) {
        Render<? extends Entity> r = INSTANCE.entityRenderersOld.get(cls);
        IRenderFactory<? extends Entity> f = INSTANCE.entityRenderers.get(cls);
        try {
            if (r == null && f != null) r = f.createRenderFor(placeholderManager());
            if (r == null) return null;
            for (Class<?> c = r.getClass(); c != null && c != Object.class; c = c.getSuperclass()) {
                for (Method m : c.getDeclaredMethods()) {
                    // getEntityTexture, by its SRG name at run time and its MCP name in a development build
                    if (!(m.getName().equals("func_110775_a") || m.getName().equals("getEntityTexture"))) continue;
                    if (m.getParameterCount() != 1 || m.getReturnType() != ResourceLocation.class || m.isBridge()) continue;
                    if (!m.getParameterTypes()[0].isInstance(instance)) continue;
                    m.setAccessible(true);
                    Object loc = m.invoke(r, instance);
                    if (loc != null) return loc.toString();
                }
            }
        } catch (Throwable t) {
            slopcraft.forge.Host.log(1, "forge: the renderer registered for " + cls.getName() + " would not name its texture: " + t);
        }
        return null;
    }

    /** the renderer registered for the class draws the mob itself: it is a renderer of the mod's own (a class outside
     *  net.minecraft) that is a RenderLivingBase - one with its own ModelBase, or one extending a vanilla mob's
     *  renderer (RenderSpider, RenderWolf, RenderZombie...) with its own model, layers, scale or skin - which is what
     *  Forge draws the mob with, vanilla's own drawing code included. A vanilla renderer handed to the mod's class as it
     *  is draws what the engine's own drawing of that kind draws, so the engine draws that one. */
    public static boolean sc_rendersItself(Class<? extends Entity> cls) {
        Render<? extends Entity> r = INSTANCE.entityRenderersOld.get(cls);
        IRenderFactory<? extends Entity> f = INSTANCE.entityRenderers.get(cls);
        try {
            if (r == null && f != null) r = f.createRenderFor(placeholderManager());
            if (r == null) return false;
            return r instanceof net.minecraft.client.renderer.entity.RenderLivingBase && !r.getClass().getName().startsWith("net.minecraft.");
        } catch (Throwable t) { /* not drawn by it */ }
        return false;
    }

    private static RenderManager placeholder;

    private static RenderManager placeholderManager() throws Exception {
        if (placeholder == null) {
            // made without running a constructor: vanilla's would build every renderer the game has
            Class<?> uc = Class.forName("sun.misc.Unsafe");
            java.lang.reflect.Field tf = uc.getDeclaredField("theUnsafe");
            tf.setAccessible(true);
            Object unsafe = tf.get(null);
            placeholder = (RenderManager) uc.getMethod("allocateInstance", Class.class).invoke(unsafe, RenderManager.class);
        }
        return placeholder;
    }
}

/* TileRenderers - the TileEntitySpecialRenderers mods bind (ClientRegistry.bindTileEntitySpecialRenderer), by tile
 * entity class; the engine's world renderer asks for the one a tile entity's class (or a superclass) has. */
package slopcraft.forge.client;

import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;

import net.minecraft.client.renderer.tileentity.TileEntitySpecialRenderer;
import net.minecraft.tileentity.TileEntity;

public final class TileRenderers {
    private TileRenderers() {}

    private static final Map<Class<?>, TileEntitySpecialRenderer<?>> RENDERERS = new ConcurrentHashMap<>();

    public static void bind(Class<? extends TileEntity> cls, TileEntitySpecialRenderer<?> r) {
        RENDERERS.put(cls, r);
        r.setRendererDispatcher(net.minecraft.client.renderer.tileentity.TileEntityRendererDispatcher.instance);
    }

    /** the renderer for a class, looked for up its superclasses as TileEntityRendererDispatcher does */
    public static TileEntitySpecialRenderer<?> of(Class<?> cls) {
        for (Class<?> c = cls; c != null && c != Object.class; c = c.getSuperclass()) {
            TileEntitySpecialRenderer<?> r = RENDERERS.get(c);
            if (r != null) {
                if (c != cls) RENDERERS.put(cls, r);
                return r;
            }
        }
        return null;
    }

    public static boolean any() { return !RENDERERS.isEmpty(); }
}

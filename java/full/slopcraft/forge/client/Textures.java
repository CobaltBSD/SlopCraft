/* Textures - a TextureMap of a mod's own (JEI's GUI sprites): stitched here from the sprites the mod registers and
 * handed to the engine (slopcraft.forge.Engine.dynamicTexture, src/textures.c tex_set_pixels) under the resource it
 * is bound by. The sheet may be stitched on any thread; it is kept here and uploaded at the start of the engine's
 * next drawing pass, on the game thread that owns the GL context. (A DynamicTexture's pixels go up by themselves:
 * DynamicTexture.updateDynamicTexture.) */
package slopcraft.forge.client;

import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.client.renderer.texture.TextureMap;
import net.minecraft.client.resources.IResource;
import net.minecraft.client.resources.IResourceManager;
import net.minecraft.util.ResourceLocation;
import slopcraft.forge.Host;

public final class Textures {
    private Textures() {}

    private static final Map<String, Object[]> PENDING = new LinkedHashMap<>();

    /** pixels (ARGB, w*h) for the texture named loc, uploaded at the next drawing pass */
    public static void upload(String loc, int w, int h, int[] argb) {
        if (loc == null || argb == null || w <= 0 || h <= 0) return;
        synchronized (PENDING) { PENDING.put(loc, new Object[] {w, h, argb.clone()}); }
    }

    /** the engine's drawing pass begins (Draw.pass): what changed goes up */
    public static void flush() {
        List<Map.Entry<String, Object[]>> now;
        synchronized (PENDING) {
            if (PENDING.isEmpty()) return;
            now = new ArrayList<>(PENDING.entrySet());
            PENDING.clear();
        }
        for (Map.Entry<String, Object[]> e : now) {
            Object[] v = e.getValue();
            try { slopcraft.forge.Engine.dynamicTexture(e.getKey(), (Integer) v[0], (Integer) v[1], (int[]) v[2]); }
            catch (Throwable t) { Host.log(1, "forge: uploading the texture " + e.getKey() + ": " + t); }
        }
    }

    /* ---- a mod's own TextureMap: TextureMap.loadTexture as vanilla runs it, the sprites stitched by this */

    /** TextureStitchEvent.Pre (the mod registers its sprites), each sprite's png read and placed on a sheet, the
     *  sheet uploaded under location, each sprite told its place (initSprite) and given its pixels, Post */
    public static void stitch(TextureMap map, String location, IResourceManager rm) {
        post(new net.minecraftforge.client.event.TextureStitchEvent.Pre(map));
        Map<String, TextureAtlasSprite> sprites = map.sc_registered();
        List<TextureAtlasSprite> placed = new ArrayList<>();
        List<int[]> pixels = new ArrayList<>();
        List<int[]> sizes = new ArrayList<>();
        for (TextureAtlasSprite s : sprites.values()) {
            int[][] img = read(rm, map.getBasePath(), s.getIconName());
            if (img == null) continue;
            placed.add(s);
            sizes.add(img[0]);
            pixels.add(img[1]);
        }
        // shelves: the sprites by height, left to right, a new row when the sheet's width is full
        Integer[] order = new Integer[placed.size()];
        for (int i = 0; i < order.length; i++) order[i] = i;
        java.util.Arrays.sort(order, (a, b) -> sizes.get(b)[1] - sizes.get(a)[1]);
        int area = 0, widest = 16;
        for (int[] sz : sizes) { area += sz[0] * sz[1]; widest = Math.max(widest, sz[0]); }
        int width = Math.max(widest, Integer.highestOneBit(Math.max(1, (int) Math.ceil(Math.sqrt(area * 1.3)))) << 1);
        int[][] at = new int[placed.size()][];
        int x = 0, y = 0, row = 0;
        for (int i : order) {
            int w = sizes.get(i)[0], h = sizes.get(i)[1];
            if (x + w > width) { x = 0; y += row; row = 0; }
            at[i] = new int[] {x, y};
            x += w;
            row = Math.max(row, h);
        }
        int height = Integer.highestOneBit(Math.max(1, y + row));
        if (height < y + row) height <<= 1;
        int[] sheet = new int[width * height];
        for (int i = 0; i < placed.size(); i++) {
            int w = sizes.get(i)[0], h = sizes.get(i)[1];
            int[] px = pixels.get(i);
            for (int r = 0; r < h; r++) System.arraycopy(px, r * w, sheet, (at[i][1] + r) * width + at[i][0], w);
            TextureAtlasSprite s = placed.get(i);
            try {
                s.setIconWidth(w);
                s.setIconHeight(h);
                s.initSprite(width, height, at[i][0], at[i][1], false);
                map.sc_uploaded(s.getIconName(), s);
            } catch (Throwable t) { Host.log(1, "forge: sprite " + s.getIconName() + " of " + location + ": " + t); }
        }
        upload(location, width, height, sheet);
        Host.log(0, "forge: " + location + ": " + placed.size() + " of " + sprites.size() + " sprite(s) on a " + width + "x" + height + " sheet");
        post(new net.minecraftforge.client.event.TextureStitchEvent.Post(map));
    }

    private static void post(net.minecraftforge.fml.common.eventhandler.Event e) {
        try { net.minecraftforge.common.MinecraftForge.EVENT_BUS.post(e); } catch (Throwable t) { Host.log(1, "forge: " + e.getClass().getSimpleName() + ": " + t); }
    }

    /** {{w, h}, argb} of a sprite's png (its first frame, for an animation), or null */
    private static int[][] read(IResourceManager rm, String base, String name) {
        ResourceLocation n = new ResourceLocation(name);
        String path = (base == null || base.isEmpty() ? "" : base + "/") + n.getPath() + ".png";
        try (IResource r = rm.getResource(new ResourceLocation(n.getNamespace(), path))) {
            java.awt.image.BufferedImage img = javax.imageio.ImageIO.read(r.getInputStream());
            if (img == null) return null;
            int w = img.getWidth(), h = Math.min(img.getHeight(), img.getWidth() * Math.max(1, img.getHeight() / Math.max(1, img.getWidth())));
            if (img.getHeight() > w && img.getHeight() % w == 0) h = w;      // an animation's strip: the first frame
            int[] px = new int[w * h];
            img.getRGB(0, 0, w, h, px, 0, w);
            return new int[][] {{w, h}, px};
        } catch (Throwable t) {
            return null;
        }
    }
}

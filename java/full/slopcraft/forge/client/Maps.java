/* Maps - a Forge mod's map items on the client, for the engine's map renderer (src/render_map.c, forge_ext.c).
 *
 * An item whose isMap() is true and which is an ItemMap (Twilight Forest's magic, maze and ore maps) is drawn as a
 * filled map is: held (ItemRenderer.renderMapFirstPerson) and in an item frame. What is drawn is the item's own
 * getMapData on the client's world - which the mod's packet handler filled - read here: the 128x128 colour bytes,
 * the decorations vanilla draws from map_icons.png, and those that draw themselves (MapDecoration.render, Forge's
 * hook - Twilight Forest's feature icons), which draw when and where the engine draws the map, in each of the two ways
 * a map is shown (in the hand, and on a frame, where only the decorations that renderOnFrame are): their drawing is
 * recorded and replayed there and then (Draw.recordHere), so what a decoration does to GL itself - a framebuffer, a
 * shader - happens in its place among the map's drawing, as under Forge, rather than when the data was read. */
package slopcraft.forge.client;

import java.util.ArrayList;
import java.util.List;

import net.minecraft.client.Minecraft;
import net.minecraft.item.Item;
import net.minecraft.item.ItemMap;
import net.minecraft.item.ItemStack;
import net.minecraft.world.storage.MapData;
import net.minecraft.world.storage.MapDecoration;
import slopcraft.forge.Host;

public final class Maps {
    private Maps() {}

    private static final java.util.Map<Item, Boolean> IS_MAP = new java.util.HashMap<>();
    private static final java.util.Set<Class<?>> FAILED = new java.util.HashSet<>();

    /** the engine asks once per item: is it a map the engine should draw as one */
    static boolean isMap(int engineItemId) {
        Item it = slopcraft.forge.Registrar.javaItem(engineItemId);
        if (it == null) return false;
        return IS_MAP.computeIfAbsent(it, k -> {
            try { return k instanceof ItemMap && k.isMap(); } catch (Throwable t) { return false; }
        });
    }

    private static boolean drawsItself(MapDecoration d) {
        Class<?> c = d.getClass();
        if (c == MapDecoration.class) return false;
        try {
            // render(int), by its name (Forge's own method, not renamed)
            return c.getMethod("render", int.class).getDeclaringClass() != MapDecoration.class;
        } catch (NoSuchMethodException e) {
            return false;
        }
    }

    /** the decorations that draw themselves, of the map last read for each item and damage, and how many vanilla
     *  decorations came before them (render's k starts there) */
    private static final java.util.Map<Long, Object[]> OWN = new java.util.HashMap<>();

    /** the map a stack shows on the client: {byte[] colours (null when their hash is still lastHash), Integer hash,
     *  int[] vanilla decorations (image, x, y, rotation, on-frame each), Integer how many draw themselves (drawn by
     *  decorations)}; null when it has no data */
    static Object[] data(byte[] stackNbt, int lastHash) {
        Minecraft mc = Minecraft.getMinecraft();
        if (mc.world == null) return null;
        ItemStack s;
        MapData d;
        try {
            s = slopcraft.forge.Bridge.stackFromNbt(stackNbt);
            if (s.isEmpty() || !(s.getItem() instanceof ItemMap)) return null;
            d = ((ItemMap) s.getItem()).getMapData(s, mc.world);
        } catch (Throwable t) {
            if (FAILED.add(t.getClass())) Host.log(1, "forge: a map's data: " + t);
            return null;
        }
        if (d == null || d.colors == null) return null;
        int hash = java.util.Arrays.hashCode(d.colors);
        List<MapDecoration> decos = new ArrayList<>(d.mapDecorations.values());
        int[] vanilla = new int[decos.size() * 5];
        int nv = 0;
        List<MapDecoration> own = new ArrayList<>();
        for (MapDecoration m : decos) {
            if (drawsItself(m)) { own.add(m); continue; }
            vanilla[nv++] = m.getImage();
            vanilla[nv++] = m.getX();
            vanilla[nv++] = m.getY();
            vanilla[nv++] = m.getRotation();
            vanilla[nv++] = m.renderOnFrame() ? 1 : 0;
        }
        long key = ((long) Item.getIdFromItem(s.getItem()) << 32) | (s.getMetadata() & 0xFFFFFFFFL);
        if (own.isEmpty()) OWN.remove(key);
        else OWN.put(key, new Object[] {own, decos.size() - own.size()});
        return new Object[] {hash == lastHash ? null : d.colors.clone(), hash, java.util.Arrays.copyOf(vanilla, nv), own.size()};
    }

    /** MapItemRenderer.Instance.render's loop for the decorations that draw themselves, as the engine draws the map
     *  (forge_ext.c mod_map_draw): render(k) at the map's own coordinates (0..128), k counting what was drawn before
     *  - recorded and replayed there and then, a mod's own GL call in its place among it ({ops, f, strings}) */
    @SuppressWarnings("unchecked")
    static Object[] decorations(int engineItem, int damage, boolean frame) {
        Item it = slopcraft.forge.Registrar.javaItem(engineItem);
        if (it == null) return null;
        Object[] o = OWN.get(((long) Item.getIdFromItem(it) << 32) | (damage & 0xFFFFFFFFL));
        if (o == null) return null;
        return record((List<MapDecoration>) o[0], frame, frame ? 0 : (Integer) o[1]);
    }

    private static Object[] record(List<MapDecoration> own, boolean frame, int first) {
        return Draw.recordHere(() -> {
            int k = first;
            for (MapDecoration m : own) {
                try {
                    if (frame && !m.renderOnFrame()) continue;
                    if (m.render(k)) k++;
                } catch (Throwable t) {
                    if (FAILED.add(m.getClass())) Host.log(1, "forge: the map decoration " + m.getClass().getName() + " failed: " + t);
                }
            }
        });
    }
}

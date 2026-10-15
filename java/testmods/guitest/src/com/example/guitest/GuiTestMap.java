/* GuiTestMap - a map item of the mod's own whose one decoration draws itself with raw GL (MapDecoration.render, as
 * Twilight Forest's feature icons do): held, the map shows a magenta square over its middle half, drawn in place
 * when the map is drawn, and config/guitest.txt says "map decoration drawn" with the index render was given. */
package com.example.guitest;

import net.minecraft.item.ItemMap;
import net.minecraft.item.ItemStack;
import net.minecraft.world.World;
import net.minecraft.world.storage.MapData;
import net.minecraft.world.storage.MapDecoration;
import org.lwjgl.opengl.GL11;

public class GuiTestMap extends ItemMap {
    private static MapData data;

    @Override
    public MapData getMapData(ItemStack stack, World world) {
        if (data == null) {
            data = new MapData("guitest_map");
            for (int i = 0; i < data.colors.length; i++) data.colors[i] = (byte) (((i / 128 + i % 128) / 16 % 2 == 0 ? 1 : 7) * 4 + 2);
            data.mapDecorations.put("own", new Own());
        }
        return data;
    }

    static final class Own extends MapDecoration {
        private static boolean logged;

        Own() { super(MapDecoration.Type.TARGET_X, (byte) 0, (byte) 0, (byte) 0); }

        @Override
        public boolean render(int index) {
            GL11.glDisable(GL11.GL_TEXTURE_2D);
            GL11.glColor4f(1.0F, 0.0F, 1.0F, 1.0F);
            GL11.glBegin(GL11.GL_QUADS);
            GL11.glVertex3f(32.0F, 96.0F, -0.04F);
            GL11.glVertex3f(96.0F, 96.0F, -0.04F);
            GL11.glVertex3f(96.0F, 32.0F, -0.04F);
            GL11.glVertex3f(32.0F, 32.0F, -0.04F);
            GL11.glEnd();
            GL11.glColor4f(1.0F, 1.0F, 1.0F, 1.0F);
            GL11.glEnable(GL11.GL_TEXTURE_2D);
            if (!logged) { logged = true; GuiTest.log("map decoration drawn index=" + index); }
            return true;
        }
    }
}

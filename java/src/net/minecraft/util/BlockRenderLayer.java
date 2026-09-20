/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.util;

public enum BlockRenderLayer {
    SOLID("Solid"), CUTOUT_MIPPED("Mipped Cutout"), CUTOUT("Cutout"), TRANSLUCENT("Translucent");
    private final String layerName;
    BlockRenderLayer(String n) { layerName = n; }
    public String toString() { return layerName; }
}

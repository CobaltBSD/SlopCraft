/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.block.material;

public class MaterialLiquid extends Material {
    public MaterialLiquid(MapColor c) { super(c); setReplaceable(); setNoPushMobility(); }
    public boolean isLiquid() { return true; }
    public boolean blocksMovement() { return false; }
    public boolean isSolid() { return false; }
}

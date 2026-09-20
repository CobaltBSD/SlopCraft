/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.block.material;

public class MaterialTransparent extends Material {
    public MaterialTransparent(MapColor c) { super(c); setReplaceable(); }
    public boolean isSolid() { return false; }
    public boolean blocksLight() { return false; }
    public boolean blocksMovement() { return false; }
}

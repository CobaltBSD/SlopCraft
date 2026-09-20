/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.block.material;

public class MaterialPortal extends Material {
    public MaterialPortal(MapColor c) { super(c); }
    public boolean isSolid() { return false; }
    public boolean blocksLight() { return false; }
    public boolean blocksMovement() { return false; }
}

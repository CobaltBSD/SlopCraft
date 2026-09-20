/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.block.material;

public class MaterialLogic extends Material {
    public MaterialLogic(MapColor c) { super(c); setAdventureModeExempt(); }
    public boolean isSolid() { return false; }
    public boolean blocksLight() { return false; }
    public boolean blocksMovement() { return false; }
}

/* The mod's one block: copper ore, which drops two of the mod's ingots. Block.setSoundType is protected in 1.12.2,
 * so a block with a sound of its own is a subclass that sets it in its constructor - which is how Forge mods do it. */
package com.example.coppercraft;

import net.minecraft.block.Block;
import net.minecraft.block.SoundType;
import net.minecraft.block.material.Material;
import net.minecraft.block.state.IBlockState;
import net.minecraft.item.Item;
import net.minecraft.util.ResourceLocation;

import java.util.Random;

public final class ModBlocks {
    private ModBlocks() {}

    public static final Block COPPER_ORE = new BlockCopperOre();

    static final class BlockCopperOre extends Block {
        BlockCopperOre() {
            super(Material.ROCK);
            this.setHardness(3.0F);
            this.setResistance(5.0F);
            this.setSoundType(SoundType.STONE);
            this.setTranslationKey(Coppercraft.MODID + ".copper_ore");
            this.setCreativeTab(ModItems.TAB);
            this.setRegistryName(new ResourceLocation(Coppercraft.MODID, "copper_ore"));
        }

        @Override
        public Item getItemDropped(IBlockState state, Random rand, int fortune) { return ModItems.COPPER_INGOT; }

        @Override
        public int quantityDropped(Random rand) { return 2; }
    }
}

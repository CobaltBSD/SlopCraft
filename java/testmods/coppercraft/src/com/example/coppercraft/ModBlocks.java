/* The mod's one block: copper ore, which drops the mod's ingot. */
package com.example.coppercraft;

import net.minecraft.block.Block;
import net.minecraft.block.material.Material;
import net.minecraft.block.SoundType;
import net.minecraft.block.state.IBlockState;
import net.minecraft.item.Item;
import net.minecraft.util.ResourceLocation;
import net.minecraft.util.math.BlockPos;
import net.minecraft.world.IBlockAccess;

import java.util.Random;

public final class ModBlocks {
    private ModBlocks() {}

    public static final Block COPPER_ORE = new Block(Material.ROCK) {
        @Override
        public Item getItemDropped(IBlockState state, Random rand, int fortune) { return ModItems.COPPER_INGOT; }

        @Override
        public int quantityDropped(Random rand) { return 2; }
    }
            .setHardness(3.0F)
            .setResistance(15.0F)
            .setSoundType(SoundType.STONE)
            .setUnlocalizedName(Coppercraft.MODID + ".copper_ore")
            .setCreativeTab(ModItems.TAB)
            .setRegistryName(new ResourceLocation(Coppercraft.MODID, "copper_ore"));
}

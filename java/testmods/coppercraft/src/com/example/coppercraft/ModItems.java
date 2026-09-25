/* The mod's items. A 1.12 mod creates them as fields and registers them from RegistryEvent.Register<Item>. */
package com.example.coppercraft;

import net.minecraft.creativetab.CreativeTabs;
import net.minecraft.entity.player.EntityPlayer;
import net.minecraft.item.Item;
import net.minecraft.item.ItemStack;
import net.minecraft.util.ActionResult;
import net.minecraft.util.EnumActionResult;
import net.minecraft.util.EnumHand;
import net.minecraft.util.ResourceLocation;
import net.minecraft.world.World;

public final class ModItems {
    private ModItems() {}

    public static final CreativeTabs TAB = new CreativeTabs(Coppercraft.MODID) {
        @Override
        public ItemStack getTabIconItem() { return new ItemStack(COPPER_INGOT); }
    };

    public static final Item COPPER_INGOT = new Item()
            .setUnlocalizedName(Coppercraft.MODID + ".copper_ingot")
            .setCreativeTab(TAB)
            .setRegistryName(new ResourceLocation(Coppercraft.MODID, "copper_ingot"));

    /* Right-click: open the mod's screen. Sneak-right-click: travel to the mod's dimension and back. */
    public static final Item COPPER_WAND = new Item() {
        @Override
        public ActionResult<ItemStack> onItemRightClick(World world, EntityPlayer player, EnumHand hand) {
            if (world.isRemote) return new ActionResult<>(EnumActionResult.SUCCESS, player.getHeldItem(hand));
            if (player.isSneaking()) {
                int to = player.dimension == Coppercraft.DIM_ID ? 0 : Coppercraft.DIM_ID;
                player.changeDimension(to);
            } else {
                player.openGui(Coppercraft.instance, Coppercraft.GUI_FORGE, world,
                               (int) player.posX, (int) player.posY, (int) player.posZ);
            }
            return new ActionResult<>(EnumActionResult.SUCCESS, player.getHeldItem(hand));
        }
    }
            .setMaxStackSize(1)
            .setUnlocalizedName(Coppercraft.MODID + ".copper_wand")
            .setCreativeTab(TAB)
            .setRegistryName(new ResourceLocation(Coppercraft.MODID, "copper_wand"));
}

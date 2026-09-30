/* PlayerFood - EntityPlayer.getFoodStats for a view: vanilla's FoodStats answering from, and acting on, the engine
 * player's hunger (src/player.c FoodStats). */
package slopcraft.forge;

import net.minecraft.entity.player.EntityPlayer;
import net.minecraft.item.ItemFood;
import net.minecraft.item.ItemStack;
import net.minecraft.nbt.NBTTagCompound;

public final class PlayerFood extends net.minecraft.util.FoodStats {
    private final EntityPlayer player;

    public PlayerFood(EntityPlayer player) { this.player = player; }

    private float[] now() { return Engine.food(player, 2, 0.0F, 0.0F); }

    @Override public void addStats(int foodLevelIn, float foodSaturationModifier) { Engine.food(player, 1, foodLevelIn, foodSaturationModifier); }
    @Override public void addStats(ItemFood foodItem, ItemStack stack) { addStats(foodItem.getHealAmount(stack), foodItem.getSaturationModifier(stack)); }
    @Override public void addExhaustion(float exhaustion) { Engine.food(player, 0, exhaustion, 0.0F); }
    @Override public void onUpdate(EntityPlayer p) {}
    @Override public void readNBT(NBTTagCompound compound) {}
    @Override public void writeNBT(NBTTagCompound compound) {}
    @Override public int getFoodLevel() { return (int) now()[0]; }
    @Override public boolean needFood() { return getFoodLevel() < 20; }
    @Override public float getSaturationLevel() { return now()[1]; }
}
